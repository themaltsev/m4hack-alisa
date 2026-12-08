#!/bin/sh
# Station-local, bounded M4 Native X v0.1.4 metrics recorder.
# It reads status and GPIO only. It never writes GPIO, Native configuration,
# Quasar/audio settings, credentials, or the physical MUTE control.

set -u
umask 077

BASE=/tmp/m4native-diag-v014
BIN=/data/opt/alisa-standalone/bin/alisa-standalone
STATE=/data/opt/alisa-standalone/state
GPIO=/sys/class/gpio/gpio414/value
FILTER=$BASE/metrics-filter.awk
LOG=$BASE/metrics.jsonl
LOCK=$BASE/collector.lock
PIDFILE=$BASE/collector.pid
RUNFILE=$BASE/run_id
MAX_SEGMENT_BYTES=2097152
ROTATIONS=3
POLL_TICKS=20             # Native status at most every 2 seconds
STATUS_TIMEOUT_TICKS=60   # kill a hung read-only status pipeline after 6 seconds
TOKEN_PATTERN='"(phase|calls|agent_connected|sent|nonzero|microphone_frames|microphone_nonzero|muted_frames|microphone_read_errors|uplink_rejected|received|loop_overruns|max_encode_us|alsa_underruns|session_ready|server_session_initialized|microphone_interval_total|encode_calls|positive_results|zero_results|negative_results|encoded_payload_bytes_total|packet_count|payload_bytes|wire_bytes|sequence_gaps|timestamp_step_anomalies_expected_960|receiver_report_count|matching_report_blocks|malformed_rtcp_packets|packets_lost_cumulative|fraction_lost|jitter_rtp_ticks|bytes_sent|bytes_received|rtt_ms|data_channel_open|peer_state|ice_state|last_server_state|capture_datagram_samples|capture_datagram_bytes|capture_empty_reads|capture_odd_datagrams|capture_queue_discarded_samples|capture_zero_fill_samples|capture_input_blocks|capture_raw_sum_squares|capture_raw_samples|capture_raw_peak|capture_queue_high_water|interval_index|interval_start_monotonic_ns|rms_dbfs|peak_dbfs|samples)"[[:space:]]*:[[:space:]]*(-?[0-9]+([.][0-9]+)?([eE][+-]?[0-9]+)?|"[A-Za-z0-9_.-]+"|true|false)|"(pre_opus|vqe_output)"[[:space:]]*:[[:space:]]*\{'
EVENT_PATTERN='"monotonic_ns"[[:space:]]*:[[:space:]]*[0-9]+[[:space:]]*,[[:space:]]*("ready_sound_phase"[[:space:]]*:[[:space:]]*"[A-Za-z0-9_.-]+"[[:space:]]*,[[:space:]]*)?"(protocol_type|type)"[[:space:]]*:[[:space:]]*"[A-Za-z0-9_.-]+"|"monotonic_ns"[[:space:]]*:[[:space:]]*[0-9]+[[:space:]]*,[[:space:]]*"protocol_type"[[:space:]]*:[[:space:]]*"[A-Za-z0-9_.-]+"'

mkdir -p "$BASE" || exit 1
chmod 700 "$BASE"

if ! mkdir "$LOCK" 2>/dev/null; then
    oldpid=$(cat "$PIDFILE" 2>/dev/null || true)
    case "$oldpid" in ''|*[!0-9]*) oldpid=0 ;; esac
    if [ "$oldpid" -gt 1 ] && kill -0 "$oldpid" 2>/dev/null; then
        exit 0
    fi
    rm -f "$PIDFILE"
    rmdir "$LOCK" 2>/dev/null || exit 1
    mkdir "$LOCK" 2>/dev/null || exit 1
fi

printf '%s\n' "$$" > "$PIDFILE"
chmod 600 "$PIDFILE"
[ -f "$RUNFILE" ] || { date -u +%Y%m%dT%H%M%SZ > "$RUNFILE"; chmod 600 "$RUNFILE"; }
RUN_ID=$(cat "$RUNFILE")
SEQ=0
if [ -f "$LOG" ]; then
    last_seq=$(tail -n 1 "$LOG" | sed -n 's/.*"seq":\([0-9][0-9]*\).*/\1/p')
    if [ -z "$last_seq" ]; then
        for segment in "$LOG.1" "$LOG.2" "$LOG.3"; do
            [ -s "$segment" ] || continue
            last_seq=$(tail -n 1 "$segment" | sed -n 's/.*"seq":\([0-9][0-9]*\).*/\1/p')
            [ -n "$last_seq" ] && break
        done
    fi
    case "$last_seq" in ''|*[!0-9]*) SEQ=0 ;; *) SEQ=$((last_seq + 1)) ;; esac
fi
LAST_CALL=
LAST_INDEX=-1
LAST_TOTAL=0
LAST_FRAMES=0
LAST_VAD_NS=0
LAST_AUDIO_NS=0
if [ -f "$BASE/event.cursor" ]; then
    IFS=' ' read -r LAST_VAD_NS LAST_AUDIO_NS < "$BASE/event.cursor"
fi
PREV_GPIO=
TICK=0
NEXT_STATUS=0
JOB=
JOB_OUT=$BASE/status-filtered.tmp
JOB_START=0
JOB_STATUS=0
PENDING_GAP=0
STATUS_STALLED_REPORTED=0

rotate_if_needed() {
    incoming=$1
    current=0
    [ -f "$LOG" ] && current=$(wc -c < "$LOG")
    [ $((current + incoming)) -lt "$MAX_SEGMENT_BYTES" ] && return 0
    rm -f "$LOG.$ROTATIONS"
    n=$ROTATIONS
    while [ "$n" -gt 1 ]; do
        prev=$((n - 1))
        [ -f "$LOG.$prev" ] && mv -f "$LOG.$prev" "$LOG.$n"
        n=$prev
    done
    [ -f "$LOG" ] && mv -f "$LOG" "$LOG.1"
    : > "$LOG"
    chmod 600 "$LOG"
}

append_raw() {
    row=$1
    size=$(printf '%s\n' "$row" | wc -c)
    rotate_if_needed "$size"
    printf '%s\n' "$row" >> "$LOG"
    SEQ=$((SEQ + 1))
}

append_event() {
    kind=$1
    utc=$2
    up=$3
    value=$4
    if [ "$value" = unknown ]; then gpio_json='"unknown"'; else gpio_json=$value; fi
    append_raw "{\"kind\":\"$kind\",\"seq\":$SEQ,\"run_id\":\"$RUN_ID\",\"utc\":\"$utc\",\"uptime_s\":$up,\"gpio414\":$gpio_json}"
}

refresh_clock() {
    now_utc=$(date -u +%Y-%m-%dT%H:%M:%SZ)
    IFS=' ' read -r uptime rest < /proc/uptime
    [ -n "$uptime" ] || uptime=0
}

cleanup() {
    if [ -n "$JOB" ] && kill -0 "$JOB" 2>/dev/null; then
        busybox kill -TERM "-$JOB" 2>/dev/null || busybox kill -TERM "$JOB" 2>/dev/null || true
    fi
    rm -f "$PIDFILE" "$JOB_OUT"
    rmdir "$LOCK" 2>/dev/null || true
}
trap 'cleanup; exit 0' INT TERM HUP

if [ ! -x "$BIN" ] || [ ! -r "$FILTER" ]; then
    exit 2
fi

if [ ! -f "$LOG" ]; then
    : > "$LOG"
    chmod 600 "$LOG"
    append_raw "{\"kind\":\"header\",\"seq\":$SEQ,\"run_id\":\"$RUN_ID\",\"utc\":\"$(date -u +%Y-%m-%dT%H:%M:%SZ)\",\"source\":\"station_local_status_gpio\",\"interval_ms\":100,\"status_poll_ms\":$((POLL_TICKS * 100)),\"gpio\":\"gpio414_read_only_0_muted_1_unmuted\",\"retention_bytes_max\":$((MAX_SEGMENT_BYTES * (ROTATIONS + 1)))}"
fi
refresh_clock
append_raw "{\"kind\":\"collector_started\",\"seq\":$SEQ,\"run_id\":\"$RUN_ID\",\"utc\":\"$now_utc\",\"uptime_s\":$uptime,\"poll_ms\":$((POLL_TICKS * 100)),\"status_timeout_ms\":$((STATUS_TIMEOUT_TICKS * 100))}"

while :; do
    IFS=' ' read -r uptime rest < /proc/uptime
    [ -n "$uptime" ] || uptime=0
    IFS= read -r gpio < "$GPIO" 2>/dev/null || gpio=unknown
    case "$gpio" in 0|1) ;; *) gpio=unknown ;; esac

    if [ "$gpio" != "$PREV_GPIO" ]; then
        refresh_clock
        if [ -n "$PREV_GPIO" ]; then
            append_event mute_transition "$now_utc" "$uptime" "$gpio"
        else
            append_event mute_observed_initial "$now_utc" "$uptime" "$gpio"
        fi
        PREV_GPIO=$gpio
    fi

    if [ -n "$JOB" ]; then
        if kill -0 "$JOB" 2>/dev/null; then
            elapsed=$((TICK - JOB_START))
            if [ "$elapsed" -ge "$STATUS_TIMEOUT_TICKS" ]; then
                refresh_clock
                busybox kill -TERM "-$JOB" 2>/dev/null || busybox kill -TERM "$JOB" 2>/dev/null || true
                sleep 0.2
                busybox kill -KILL "-$JOB" 2>/dev/null || busybox kill -KILL "$JOB" 2>/dev/null || true
                wait "$JOB" 2>/dev/null || true
                JOB=
                rm -f "$JOB_OUT"
                append_raw "{\"kind\":\"status_timeout\",\"seq\":$SEQ,\"run_id\":\"$RUN_ID\",\"utc\":\"$now_utc\",\"uptime_s\":$uptime,\"timeout_ms\":$((STATUS_TIMEOUT_TICKS * 100)),\"call\":${LAST_CALL:-0}}"
                PENDING_GAP=1
                NEXT_STATUS=$((TICK + POLL_TICKS))
            fi
        else
            wait "$JOB"
            JOB_STATUS=$?
            JOB=
            refresh_clock
            if [ "$JOB_STATUS" -eq 0 ] && [ -s "$JOB_OUT" ]; then
                cursor=$(tail -n 1 "$JOB_OUT")
                new_call=$(printf '%s\n' "$cursor" | sed -n 's/.*"call":\([0-9][0-9]*\).*/\1/p')
                new_index=$(printf '%s\n' "$cursor" | sed -n 's/.*"index":\(-\{0,1\}[0-9][0-9]*\).*/\1/p')
                new_total=$(printf '%s\n' "$cursor" | sed -n 's/.*"total":\([0-9][0-9]*\).*/\1/p')
                new_frames=$(printf '%s\n' "$cursor" | sed -n 's/.*"microphone_frames":\([0-9][0-9]*\).*/\1/p')
                new_seq=$(printf '%s\n' "$cursor" | sed -n 's/.*"seq":\([0-9][0-9]*\).*/\1/p')
                new_vad_ns=$(printf '%s\n' "$cursor" | sed -n 's/.*"vad_ns":\([0-9][0-9]*\).*/\1/p')
                new_audio_ns=$(printf '%s\n' "$cursor" | sed -n 's/.*"audio_ns":\([0-9][0-9]*\).*/\1/p')
                [ -n "$new_index" ] || new_index=-1
                case "$new_index" in -1) index_check=0 ;; *) index_check=$new_index ;; esac
                [ -n "$new_total" ] || new_total=0
                [ -n "$new_frames" ] || new_frames=0
                [ -n "$new_vad_ns" ] || new_vad_ns=0
                [ -n "$new_audio_ns" ] || new_audio_ns=0
                case "$new_call:$index_check:$new_total:$new_frames:$new_seq:$new_vad_ns:$new_audio_ns" in *[!0-9:]*) new_call=; esac
                if [ -n "$new_call" ]; then
                    stalled=0
                    if [ -n "$LAST_CALL" ] && [ "$new_call" = "$LAST_CALL" ] && [ "$new_total" = "$LAST_TOTAL" ] && [ "$new_frames" -gt "$LAST_FRAMES" ] && [ "$STATUS_STALLED_REPORTED" -eq 0 ]; then
                        stalled=1
                        STATUS_STALLED_REPORTED=1
                    fi
                    [ "$new_call" = "${LAST_CALL:-}" ] || STATUS_STALLED_REPORTED=0
                    sed '$d' "$JOB_OUT" > "$BASE/append.tmp"
                    batch=$(wc -c < "$BASE/append.tmp")
                    rotate_if_needed "$batch"
                    cat "$BASE/append.tmp" >> "$LOG"
                    [ "$new_seq" -ge "$SEQ" ] && SEQ=$((new_seq + 1))
                    if [ "$stalled" -eq 1 ]; then
                        append_raw "{\"kind\":\"pcm_interval_source_stalled\",\"seq\":$SEQ,\"run_id\":\"$RUN_ID\",\"utc\":\"$now_utc\",\"call\":$new_call,\"interval_total\":$new_total,\"microphone_frames_delta\":$((new_frames - LAST_FRAMES))}"
                    fi
                    LAST_CALL=$new_call
                    LAST_INDEX=$new_index
                    LAST_TOTAL=$new_total
                    LAST_FRAMES=$new_frames
                    LAST_VAD_NS=$new_vad_ns
                    LAST_AUDIO_NS=$new_audio_ns
                    printf '%s %s\n' "$LAST_VAD_NS" "$LAST_AUDIO_NS" > "$BASE/event.cursor"
                    chmod 600 "$BASE/event.cursor"
                    rm -f "$BASE/append.tmp"
                    if [ "$PENDING_GAP" -eq 1 ]; then
                        append_raw "{\"kind\":\"status_resumed\",\"seq\":$SEQ,\"run_id\":\"$RUN_ID\",\"utc\":\"$now_utc\",\"call\":$new_call}"
                        PENDING_GAP=0
                    fi
                else
                    append_raw "{\"kind\":\"status_parse_error\",\"seq\":$SEQ,\"run_id\":\"$RUN_ID\",\"utc\":\"$now_utc\",\"reason\":\"cursor_missing\"}"
                fi
                rm -f "$JOB_OUT"
            else
                rm -f "$JOB_OUT"
                append_raw "{\"kind\":\"status_read_error\",\"seq\":$SEQ,\"run_id\":\"$RUN_ID\",\"utc\":\"$now_utc\",\"uptime_s\":$uptime,\"exit_code\":$JOB_STATUS}"
                PENDING_GAP=1
            fi
            NEXT_STATUS=$((TICK + POLL_TICKS))
        fi
    fi

    if [ -z "$JOB" ] && [ "$TICK" -ge "$NEXT_STATUS" ]; then
        refresh_clock
        export BIN STATE FILTER SEQ LAST_INDEX LAST_CALL RUN_ID now_utc uptime gpio JOB_OUT LAST_VAD_NS LAST_AUDIO_NS LAST_FRAMES LAST_TOTAL TOKEN_PATTERN EVENT_PATTERN
        busybox setsid /bin/sh -c '"$BIN" status "$STATE" 2>/dev/null | tr -d "\r\n" | busybox grep -oE "$TOKEN_PATTERN|$EVENT_PATTERN" | busybox awk -v seq0="$((SEQ - 1))" -v last_index0="${LAST_INDEX:--1}" -v last_call0="$LAST_CALL" -v last_frames0="$LAST_FRAMES" -v last_total0="$LAST_TOTAL" -v vad_ns0="$LAST_VAD_NS" -v audio_ns0="$LAST_AUDIO_NS" -v run_id="$RUN_ID" -v utc="$now_utc" -v uptime_s="$uptime" -v gpio="$gpio" -f "$FILTER"' > "$JOB_OUT" 2>/dev/null &
        JOB=$!
        JOB_START=$TICK
        NEXT_STATUS=$((TICK + POLL_TICKS))
    fi

    sleep 0.1
    TICK=$((TICK + 1))
done
