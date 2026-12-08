# Fast allowlist filter for grep -oE tokens from Native status. Raw status JSON
# is never persisted. PCM fields are paired by their pre_opus/vqe_output object
# markers and emitted once per interval index.

function allowed_event(v) {
    return index("|speech_started|speech_stopped|server_vad|input_audio_buffer.timeout_triggered|input_audio_buffer.cleared|response.cancelled|chat_message_delta|session_bootstrap|startup_telemetry|state_update|thinking_update|relay_message_processed|spawn_update|goodbye|error|session.error|input_audio_buffer.speech_started|input_audio_buffer.speech_stopped|input_audio_buffer.committed|conversation.item.input_audio_transcription.delta|conversation.item.input_audio_transcription.completed|conversation.item.input_audio_transcription.failed|response.created|response.output_item.added|response.audio.delta|response.audio.done|response.done|", "|" v "|") > 0
}

function safe_enum(key, v) {
    if (key == "phase") return index("|idle|connecting|active|stopping|", "|" v "|") ? v : "unknown"
    if (key == "last_server_state") return index("|listening|thinking|speaking|idle|", "|" v "|") ? v : "unknown"
    if (key == "peer_state") return index("|new|connecting|connected|failed|disconnected|closed|", "|" v "|") ? v : "unknown"
    if (key == "ice_state") return index("|new|checking|connected|completed|failed|disconnected|closed|", "|" v "|") ? v : "unknown"
    return "unknown"
}

function save_pcm(idx, mono, pre_rms, pre_peak, pre_samples, vqe_rms, vqe_peak, vqe_samples) {
    if (mono !~ /^[0-9]+$/ || pre_samples !~ /^[0-9]+$/ || vqe_samples !~ /^[0-9]+$/ || pre_rms !~ /^-?[0-9]+([.][0-9]+)?([eE][+-]?[0-9]+)?$/ || pre_peak !~ /^-?[0-9]+([.][0-9]+)?([eE][+-]?[0-9]+)?$/ || vqe_rms !~ /^-?[0-9]+([.][0-9]+)?([eE][+-]?[0-9]+)?$/ || vqe_peak !~ /^-?[0-9]+([.][0-9]+)?([eE][+-]?[0-9]+)?$/) return
    pcm_count++
    pcm_index[pcm_count] = idx
    pcm_mono[pcm_count] = mono
    pcm_pre_rms[pcm_count] = pre_rms
    pcm_pre_peak[pcm_count] = pre_peak
    pcm_pre_samples[pcm_count] = pre_samples
    pcm_vqe_rms[pcm_count] = vqe_rms
    pcm_vqe_peak[pcm_count] = vqe_peak
    pcm_vqe_samples[pcm_count] = vqe_samples
}

{
    line = $0
    if (line ~ /^"(pre_opus|vqe_output)"[[:space:]]*:[[:space:]]*\{/) {
        section = (line ~ /^"pre_opus"/ ? "pre" : "vqe")
        section_rms = section_peak = section_samples = ""
        next
    }
    if (line ~ /^"monotonic_ns"/) {
        event_line = line
        sub(/^"monotonic_ns"[[:space:]]*:[[:space:]]*/, "", event_line)
        mono = event_line
        sub(/[^0-9].*/, "", mono)
        source = (event_line ~ /"protocol_type"/ ? "vad" : "audio")
        sub(/^.*"(protocol_type|type)"[[:space:]]*:[[:space:]]*"/, "", event_line)
        ty = event_line
        sub(/".*$/, "", ty)
        if (allowed_event(ty) && mono ~ /^[0-9]+$/) {
            if (source == "vad" && mono + 0 > vad_ns + 0) {
                vad_ns = mono + 0
                event_count++
                event_types[event_count] = ty
                event_times[event_count] = mono
                event_sources[event_count] = source
            } else if (source == "audio" && mono + 0 > audio_ns + 0) {
                audio_ns = mono + 0
                event_count++
                event_types[event_count] = ty
                event_times[event_count] = mono
                event_sources[event_count] = source
            }
        }
        next
    }
    colon = index(line, ":")
    if (colon < 3) next
    quote_end = index(substr(line, 2), "\"") + 1
    if (quote_end < 3) next
    key = substr(line, 2, quote_end - 2)
    value = substr(line, colon + 1)
    sub(/^[[:space:]]+/, "", value)
    sub(/[[:space:]]+$/, "", value)
    sub(/^"/, "", value)
    sub(/"$/, "", value)

    if (key == "calls") {
        value_map[key] = value; call = value
        if (last_call0 != "" && call != last_call0) previous_index = -1
        next
    }
    if (key == "interval_index") { current_index = value + 0; pre_ready = vqe_ready = 0; section = ""; next }
    if (key == "interval_start_monotonic_ns") { current_mono = value; next }
    if (key == "rms_dbfs" || key == "peak_dbfs" || key == "samples") {
        if (section == "pre") {
            if (key == "rms_dbfs") section_rms = value
            if (key == "peak_dbfs") section_peak = value
            if (key == "samples") {
                section_samples = value
                pre_rms = section_rms; pre_peak = section_peak; pre_samples = section_samples
                pre_index = current_index; pre_mono = current_mono; pre_ready = 1
                if (vqe_ready) { save_pcm(current_index, current_mono, pre_rms, pre_peak, pre_samples, vqe_rms, vqe_peak, vqe_samples); pre_ready = vqe_ready = 0 }
            }
        } else if (section == "vqe") {
            if (key == "rms_dbfs") section_rms = value
            if (key == "peak_dbfs") section_peak = value
            if (key == "samples") {
                section_samples = value
                vqe_rms = section_rms; vqe_peak = section_peak; vqe_samples = section_samples; vqe_ready = 1
                if (pre_ready && pre_index == current_index) { save_pcm(current_index, pre_mono, pre_rms, pre_peak, pre_samples, vqe_rms, vqe_peak, vqe_samples); pre_ready = vqe_ready = 0 }
            }
        }
        next
    }
    if (key == "packets_lost_cumulative" || key == "fraction_lost" || key == "jitter_rtp_ticks") {
        value_map[key] = value; next
    }
    if (key == "phase" || key == "last_server_state" || key == "peer_state" || key == "ice_state") {
        value_map[key] = safe_enum(key, value); next
    }
    if (key == "agent_connected" || key == "sent" || key == "nonzero" ||
        key == "microphone_frames" || key == "microphone_nonzero" || key == "muted_frames" ||
        key == "microphone_read_errors" || key == "uplink_rejected" || key == "received" ||
        key == "loop_overruns" || key == "max_encode_us" || key == "alsa_underruns" ||
        key == "session_ready" || key == "server_session_initialized" ||
        key == "microphone_interval_total" || key == "encode_calls" ||
        key == "positive_results" || key == "zero_results" || key == "negative_results" ||
        key == "encoded_payload_bytes_total" || key == "packet_count" || key == "payload_bytes" ||
        key == "wire_bytes" || key == "sequence_gaps" ||
        key == "timestamp_step_anomalies_expected_960" || key == "receiver_report_count" ||
        key == "matching_report_blocks" || key == "malformed_rtcp_packets" ||
        key == "bytes_sent" || key == "bytes_received" || key == "rtt_ms" ||
        key == "data_channel_open" ||
        key == "capture_datagram_samples" ||
        key == "capture_datagram_bytes" ||
        key == "capture_empty_reads" ||
        key == "capture_odd_datagrams" ||
        key == "capture_queue_discarded_samples" ||
        key == "capture_zero_fill_samples" ||
        key == "capture_input_blocks" ||
        key == "capture_raw_sum_squares" ||
        key == "capture_raw_samples" ||
        key == "capture_raw_peak" ||
        key == "capture_queue_high_water") value_map[key] = value
}

function val(key, v) { v=value_map[key]; if (key ~ /^(phase|last_server_state|peer_state|ice_state)$/) return v=="" ? "unknown" : v; return (v ~ /^-?[0-9]+([.][0-9]+)?([eE][+-]?[0-9]+)?$/ || v=="true" || v=="false") ? v : "null" }

BEGIN {
    vad_ns = vad_ns0 + 0; audio_ns = audio_ns0 + 0
    previous_index = last_index0 + 0
    out_seq = seq0 + 0
}

END {
    if (val("calls") !~ /^[0-9]+$/ || val("phase") !~ /^(idle|connecting|active|stopping)$/ || uptime_s !~ /^[0-9]+([.][0-9]+)?$/ || run_id == "" || utc == "") exit 2
    if (gpio != "0" && gpio != "1") gpio = "\"unknown\""
    call = val("calls")
    if (last_call0 != "" && call != last_call0) previous_index = -1
    if (val("microphone_frames") != "null" && val("microphone_frames")+0 < last_frames0+0) previous_index = -1
    if (val("microphone_interval_total") != "null" && val("microphone_interval_total")+0 < last_total0+0) previous_index = -1
    if (val("phase") == "active" || val("phase") == "idle" || val("phase") == "stopping") {
        for (i = 1; i <= pcm_count; i++) {
            idx = pcm_index[i] + 0
            if (idx <= previous_index) continue
            if (previous_index >= 0 && idx > previous_index + 1) {
                out_seq++
                printf("{\"kind\":\"pcm_interval_gap\",\"seq\":%d,\"run_id\":\"%s\",\"call\":%s,\"missing_from_index\":%d,\"missing_to_index\":%d,\"missing_count\":%d,\"observed_utc\":\"%s\"}\n", out_seq, run_id, call, previous_index + 1, idx - 1, idx - previous_index - 1, utc)
            }
            out_seq++
            interval_uptime = pcm_mono[i] / 1000000000
            printf("{\"kind\":\"pcm_interval\",\"seq\":%d,\"run_id\":\"%s\",\"call\":%s,\"index\":%d,\"interval_monotonic_ns\":%s,\"uptime_s\":%.3f,\"observed_utc\":\"%s\",\"pre_opus\":{\"rms_dbfs\":%s,\"peak_dbfs\":%s,\"samples\":%s},\"vqe\":{\"rms_dbfs\":%s,\"peak_dbfs\":%s,\"samples\":%s}}\n", out_seq, run_id, call, idx, pcm_mono[i], interval_uptime, utc, pcm_pre_rms[i], pcm_pre_peak[i], pcm_pre_samples[i], pcm_vqe_rms[i], pcm_vqe_peak[i], pcm_vqe_samples[i])
            previous_index = idx
        }
    }
    latest_index = previous_index
    total = val("microphone_interval_total"); if (total == "null") total = 0
    frames = val("microphone_frames"); if (frames == "null") frames = 0

    out_seq++
    printf("{\"kind\":\"call_snapshot\",\"seq\":%d,\"run_id\":\"%s\",\"utc\":\"%s\",\"uptime_s\":%s,\"gpio414\":%s,\"call\":%s,\"phase\":\"%s\",\"audio\":{\"sent\":%s,\"nonzero\":%s,\"microphone_frames\":%s,\"microphone_nonzero\":%s,\"muted_frames\":%s,\"microphone_read_errors\":%s,\"uplink_rejected\":%s,\"received\":%s,\"last_server_state\":\"%s\",\"session_ready\":%s,\"server_session_initialized\":%s,\"opus\":{\"encode_calls\":%s,\"positive_results\":%s,\"zero_results\":%s,\"negative_results\":%s,\"encoded_payload_bytes_total\":%s},\"rtp\":{\"packet_count\":%s,\"payload_bytes\":%s,\"wire_bytes\":%s,\"sequence_gaps\":%s,\"timestamp_step_anomalies\":%s},\"rtcp\":{\"receiver_report_count\":%s,\"matching_report_blocks\":%s,\"loss_cumulative\":%s,\"fraction_lost\":%s,\"jitter_rtp_ticks\":%s,\"malformed_packets\":%s},\"sctp\":{\"bytes_sent\":%s,\"bytes_received\":%s,\"rtt_ms\":%s},\"webrtc\":{\"peer_state\":\"%s\",\"ice_state\":\"%s\",\"data_channel_open\":%s}}}\n", \
      out_seq, run_id, utc, uptime_s, gpio, call, val("phase"), val("sent"), val("nonzero"), val("microphone_frames"), val("microphone_nonzero"), val("muted_frames"), val("microphone_read_errors"), val("uplink_rejected"), val("received"), val("last_server_state"), val("session_ready"), val("server_session_initialized"), val("encode_calls"), val("positive_results"), val("zero_results"), val("negative_results"), val("encoded_payload_bytes_total"), val("packet_count"), val("payload_bytes"), val("wire_bytes"), val("sequence_gaps"), val("timestamp_step_anomalies_expected_960"), val("receiver_report_count"), val("matching_report_blocks"), val("packets_lost_cumulative"), val("fraction_lost"), val("jitter_rtp_ticks"), val("malformed_rtcp_packets"), val("bytes_sent"), val("bytes_received"), val("rtt_ms"), val("peer_state"), val("ice_state"), val("data_channel_open"))

    out_seq++
    printf("{\"kind\":\"capture_pipeline\",\"seq\":%d,\"run_id\":\"%s\",\"call\":%s,\"uptime_s\":%s", out_seq, run_id, call, uptime_s)
    printf(",\"capture_datagram_samples\":%s", val("capture_datagram_samples"))
    printf(",\"capture_datagram_bytes\":%s", val("capture_datagram_bytes"))
    printf(",\"capture_empty_reads\":%s", val("capture_empty_reads"))
    printf(",\"capture_odd_datagrams\":%s", val("capture_odd_datagrams"))
    printf(",\"capture_queue_discarded_samples\":%s", val("capture_queue_discarded_samples"))
    printf(",\"capture_zero_fill_samples\":%s", val("capture_zero_fill_samples"))
    printf(",\"capture_input_blocks\":%s", val("capture_input_blocks"))
    printf(",\"capture_raw_sum_squares\":%s", val("capture_raw_sum_squares"))
    printf(",\"capture_raw_samples\":%s", val("capture_raw_samples"))
    printf(",\"capture_raw_peak\":%s", val("capture_raw_peak"))
    printf(",\"capture_queue_high_water\":%s", val("capture_queue_high_water"))
    printf("}\n")
    for (i = 1; i <= event_count; i++) {
        out_seq++
        printf("{\"kind\":\"server_event\",\"seq\":%d,\"run_id\":\"%s\",\"call\":%s,\"source\":\"%s\",\"type\":\"%s\",\"monotonic_ns\":%s,\"observed_utc\":\"%s\"}\n", out_seq, run_id, call, event_sources[i], event_types[i], event_times[i], utc)
    }
    printf("{\"kind\":\"cursor\",\"seq\":%d,\"run_id\":\"%s\",\"call\":%s,\"index\":%d,\"total\":%s,\"microphone_frames\":%s,\"vad_ns\":%.0f,\"audio_ns\":%.0f}\n", out_seq, run_id, call, latest_index, total, frames, vad_ns, audio_ns)
}
