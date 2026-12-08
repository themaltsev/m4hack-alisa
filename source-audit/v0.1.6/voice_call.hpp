#pragma once
#include "common.hpp"
#include "web_auth.hpp"
#include "alsa.hpp"
#include "playout.hpp"
#ifdef ALISA_USE_NETEQ
#include "neteq_c.h"
#else
#include "tempo.hpp"
#endif
#ifdef ALISA_TRANSPORT_STUDY
#include "transport_audit.hpp"
#endif
#include "effects.hpp"
#include "voice_state.hpp"
#include "probe_audio.hpp"
#include "ready_sound.hpp"
#include "transport_diagnostics.hpp"
#include "resource_diagnostics.hpp"
#include <rtc/rtc.hpp>
#include <opus.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <thread>
#include <sys/socket.h>
#include <sys/un.h>

struct CallOptions {
    std::string voice="cove",device="default",microphone;
    std::string conversation_id,parent_message_id,voice_session_id;
    std::string synthetic_text="Проверка экспериментального клиента. Ответь одним словом: готово.";
    std::string expected_reply="готов";
    std::vector<int16_t> probe_pcm;
    bool probe=false;
    bool authenticated=false;
    Clock::time_point command_opened_at=Clock::now();
    std::optional<Clock::time_point> previous_session_end;
    fs::path sound_config,sound_directory;
    std::function<bool()> focus_ready,session_current;
#ifdef ALISA_TRANSPORT_STUDY
    bool normal_speed=false,correct_receiver_reports=false;
#endif
    std::function<void(const json &)> update;
    std::function<void()> connected;
};

class VoiceCall:public std::enable_shared_from_this<VoiceCall> {
    CallOptions options;
    std::shared_ptr<rtc::PeerConnection> pc;
    std::shared_ptr<rtc::Track> track;
    std::shared_ptr<rtc::DataChannel> dc;
    std::shared_ptr<rtc::RtpPacketizationConfig> rtp_config;
    std::shared_ptr<M4TransportDiagnostics> transport_diagnostics;
    std::shared_ptr<CallResourceDiagnostics> resource_diagnostics=std::make_shared<CallResourceDiagnostics>();
#ifdef ALISA_TRANSPORT_STUDY
    std::shared_ptr<TransportAudit> transport_study_audit;
#endif
    mutable std::mutex mutex;
    std::mutex callback_mutex;bool accept_updates=true;
    std::condition_variable changed;
    std::atomic<bool> stop_requested{false},gathered{false},channel_open{false},failed{false};
    std::atomic<bool> server_session_initialized{false},session_ready{false};
    std::atomic<bool> soft_reset_done{false},fresh_capture_ready{false};
    std::atomic<uint64_t> soft_reset_discarded_samples{0};
    std::atomic<int> soft_reset_elapsed_ms{-1};
    std::atomic<bool> assistant_seen{false},probe_reply_match{false};
    std::atomic<bool> is_speaking{false};
    std::atomic<bool> flush_output{false};
    std::map<std::string,unsigned int> event_types;
    json server_audio_events=json::array();
    struct LevelAccumulator {
        uint64_t sum_squares=0,samples=0;int peak=0;
        void add(const int16_t *values,size_t count){for(size_t i=0;i<count;++i){const int v=values[i];sum_squares+=static_cast<uint64_t>(v*v);peak=std::max(peak,std::abs(v));++samples;}}
        json value()const{
            const double rms=samples?std::sqrt(static_cast<double>(sum_squares)/samples):0.0;
            const double rms_dbfs=20.0*std::log10(std::max(rms/32768.0,1e-6));
            const double peak_dbfs=20.0*std::log10(std::max(static_cast<double>(peak)/32768.0,1e-6));
            return {{"rms",rms},{"rms_dbfs",rms_dbfs},{"peak",peak},{"peak_dbfs",peak_dbfs},{"samples",samples}};
        }
        void clear(){sum_squares=0;samples=0;peak=0;}
    };
    mutable std::mutex diagnostic_mutex;
    json server_vad_events=json::array();
    struct MicrophoneInterval {
        int64_t monotonic_ns=0,interval_start_monotonic_ns=0;
        uint64_t vqe_sum_squares=0,opus_sum_squares=0;
        uint32_t samples=0;uint16_t vqe_peak=0,opus_peak=0;
        uint8_t sound_phase=0;double sound_overlap_ms=0.0;
    };
    static constexpr uint32_t max_microphone_intervals=6000;
    std::array<MicrophoneInterval,max_microphone_intervals> microphone_intervals{};
    std::atomic<uint32_t> microphone_interval_count{0};
    LevelAccumulator vqe_level,opus_level;unsigned int level_frames=0;
    std::atomic<int64_t> ready_sound_start_mono_ns{-1},ready_sound_end_mono_ns{-1};
    std::string session_end_reason,session_end_initiator;int64_t session_end_mono_ns=-1;
    std::string caption_role,probe_caption;
    VoiceServerState server_state;
    std::atomic<rtc::PeerConnection::State> peer_state{rtc::PeerConnection::State::New};
    std::atomic<rtc::PeerConnection::IceState> ice_state{rtc::PeerConnection::IceState::New};
    static const char *peer_name(rtc::PeerConnection::State state){
        using State=rtc::PeerConnection::State;
        switch(state){
            case State::New:return "new";case State::Connecting:return "connecting";
            case State::Connected:return "connected";case State::Disconnected:return "disconnected";
            case State::Failed:return "failed";case State::Closed:return "closed";
        }return "unknown";
    }
    static const char *ice_name(rtc::PeerConnection::IceState state){
        using State=rtc::PeerConnection::IceState;
        switch(state){
            case State::New:return "new";case State::Checking:return "checking";
            case State::Connected:return "connected";case State::Completed:return "completed";
            case State::Failed:return "failed";case State::Disconnected:return "disconnected";
            case State::Closed:return "closed";
        }return "unknown";
    }
#ifdef ALISA_USE_NETEQ
    RtpPlayout playout{true}; // Bounded header/timing telemetry, no audio queue.
    std::unique_ptr<AlisaNetEq,decltype(&alisa_neteq_destroy)> neteq{nullptr,alisa_neteq_destroy};
#else
    RtpPlayout playout;
#endif
    Clock::time_point quiet_until{};
    std::atomic<unsigned int> sent{0},decoded{0},nonzero{0};
    std::atomic<unsigned int> send_accepted{0};
    std::atomic<uint64_t> opus_encode_calls{0},opus_encoded_frames{0},opus_zero_outputs{0},opus_encode_errors{0},opus_encoded_bytes{0};
    std::atomic<unsigned int> opus_payload_min{std::numeric_limits<unsigned int>::max()},opus_payload_max{0};
    std::atomic<unsigned int> audible_blocks{0};
    std::atomic<unsigned int> loop_overruns{0},max_encode_us{0},max_write_us{0};
    std::atomic<unsigned int> interruptions{0},starvation_events{0},starvation_blocks{0},speech_gap_blocks{0},tempo_blocks{0};
    std::atomic<int> tempo_permille{1000},minimum_tempo_permille{1000},reserve_ms{0};
    std::atomic<unsigned int> max_render_us{0};
    std::atomic<unsigned int> alsa_underruns{0};
#ifdef ALISA_TRANSPORT_STUDY
    std::atomic<unsigned int> max_receive_lock_us{0},max_publish_us{0};
#endif
    std::atomic<bool> open_cue_played{false};
    std::atomic<unsigned int> microphone_frames{0},microphone_nonzero{0},muted_frames{0},microphone_read_errors{0};
    std::atomic<bool> microphone_bound{false};
    std::atomic<int64_t> microphone_socket_created_mono_ns{-1},first_pcm_mono_ns{-1},first_nonzero_pcm_mono_ns{-1},first_gpt_response_mono_ns{-1};
    std::atomic<unsigned int> stale_pcm_packets{0},stale_pcm_samples{0};
    std::atomic<bool> stale_pcm_drain_limit_hit{false};
    std::atomic<unsigned int> uplink_rejected{0},probe_pcm_sent{0},probe_answer_blocks{0};
    std::atomic<uint64_t> capture_datagram_samples{0},capture_datagram_bytes{0},capture_empty_reads{0},
        capture_odd_datagrams{0},capture_queue_discarded_samples{0},capture_zero_fill_samples{0},
        capture_input_blocks{0},capture_raw_sum_squares{0},capture_raw_samples{0};
    std::atomic<unsigned int> capture_raw_peak{0},capture_queue_high_water{0};
    const Clock::time_point call_start=Clock::now();
    std::atomic<int> channel_open_ms{-1},first_mic_ms{-1},first_uplink_ms{-1},first_speech_ms{-1},goodbye_ms{-1};
    m4x::ReadySoundEngine ready_sound;
    m4x::ReadyOnce ready_latch;
    bool ready_sound_enabled=true,ready_sound_fallback=true;
    std::atomic<bool> ready_sound_attempted{false},ready_sound_started{false},ready_sound_finished{false};
    bool ready_sound_end_pending=false;
    std::atomic<bool> ready_sound_skipped{false},ready_sound_cancelled{false};
    unsigned int ready_sound_volume=70;
    std::string ready_sound_file="gpt-ready-sound.wav",ready_sound_load_error,ready_sound_source;
    std::string call_id,local_session_id;
    Clock::time_point ready_at{},sound_started_at{};
    std::atomic<int> command_to_ready_ms{-1},command_to_sound_start_ms{-1},sound_duration_ms{-1};
    std::atomic<bool> ready_events_finalized{false};
    mutable std::mutex ready_events_mutex;
    json ready_sound_events=json::array();

    static int elapsed_ms(Clock::time_point from,Clock::time_point to){
        if(from==Clock::time_point{}||to<from)return -1;
        return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(to-from).count());
    }
    static int64_t monotonic_ns(Clock::time_point at=Clock::now()){
        return std::chrono::duration_cast<std::chrono::nanoseconds>(at.time_since_epoch()).count();
    }
    const char *sound_phase(int64_t at)const{
        const auto start=ready_sound_start_mono_ns.load(),end=ready_sound_end_mono_ns.load();
        if(start<0||at<start)return "before";
        if(end<0||at<=end)return "during";
        return "after";
    }
    double sound_overlap_ms(int64_t from,int64_t to)const{
        const auto start=ready_sound_start_mono_ns.load(),end=ready_sound_end_mono_ns.load();
        if(start<0)return 0.0;
        const auto overlap_start=std::max(from,start);
        const auto overlap_end=std::min(to,end<0?to:end);
        return overlap_end>overlap_start?static_cast<double>(overlap_end-overlap_start)/1000000.0:0.0;
    }
    void record_microphone_interval(const int16_t *vqe,const int16_t *opus,size_t count){
        vqe_level.add(vqe,count);opus_level.add(opus,count);
        if(++level_frames<5)return;
        const auto stamp=monotonic_ns(),from=stamp-100000000;
        const auto index=microphone_interval_count.load(std::memory_order_relaxed);
        if(index<max_microphone_intervals){
            const auto phase=sound_phase(stamp);
            microphone_intervals[index]={stamp,from,vqe_level.sum_squares,opus_level.sum_squares,
                static_cast<uint32_t>(vqe_level.samples),static_cast<uint16_t>(vqe_level.peak),
                static_cast<uint16_t>(opus_level.peak),static_cast<uint8_t>(phase[0]=='b'?0:phase[0]=='d'?1:2),
                sound_overlap_ms(from,stamp)};
            microphone_interval_count.store(index+1,std::memory_order_release);
        }
        level_frames=0;vqe_level.clear();opus_level.clear();
    }
    void record_opus_result(int size){
        ++opus_encode_calls;
        if(size<0){++opus_encode_errors;return;}
        if(size==0){++opus_zero_outputs;return;}
        ++opus_encoded_frames;opus_encoded_bytes+=static_cast<unsigned int>(size);
        auto value=static_cast<unsigned int>(size),minimum=opus_payload_min.load();
        while(value<minimum&&!opus_payload_min.compare_exchange_weak(minimum,value)){}
        auto maximum=opus_payload_max.load();
        while(value>maximum&&!opus_payload_max.compare_exchange_weak(maximum,value)){}
    }
    void record_server_vad(const std::string &kind){
        std::string event_name;
        if(kind=="input_audio_buffer.speech_started"||kind=="speech_started")event_name="speech_started";
        else if(kind=="input_audio_buffer.speech_stopped"||kind=="speech_stopped")event_name="speech_stopped";
        else if(kind=="input_audio_buffer.timeout_triggered")event_name="speech_timeout";
        else if(kind.find("vad")!=std::string::npos)event_name="server_vad_event";
        else return;
        const bool known_type=kind=="input_audio_buffer.speech_started"||kind=="input_audio_buffer.speech_stopped"||
            kind=="input_audio_buffer.timeout_triggered"||kind=="speech_started"||kind=="speech_stopped";
        const auto stamp=monotonic_ns();
        json event={{"event",event_name},{"protocol_type",known_type?kind:"server_vad"},{"monotonic_ns",stamp},{"call_id",call_id},{"session_id",local_session_id},
            {"ready_sound_phase",sound_phase(stamp)}};
        std::lock_guard<std::mutex> lock(diagnostic_mutex);
        if(server_vad_events.size()<256)server_vad_events.push_back(std::move(event));
    }
    void record_server_audio_event(const std::string &kind){
        static const std::array<const char *,12> observed={
            "input_audio_buffer.speech_started","input_audio_buffer.speech_stopped",
            "input_audio_buffer.timeout_triggered","input_audio_buffer.committed",
            "input_audio_buffer.cleared","conversation.item.input_audio_transcription.completed",
            "response.created","response.done","response.cancelled","response.audio.done",
            "chat_message_delta","goodbye"};
        if(std::none_of(observed.begin(),observed.end(),[&](const char *name){return kind==name;}))return;
        std::lock_guard<std::mutex> lock(diagnostic_mutex);
        if(server_audio_events.size()<128)server_audio_events.push_back({{"type",kind},{"monotonic_ns",monotonic_ns()}});
    }
    void set_session_end(const std::string &reason,const std::string &initiator){
        std::lock_guard<std::mutex> lock(diagnostic_mutex);
        if(session_end_mono_ns>=0)return;
        session_end_reason=reason;session_end_initiator=initiator;session_end_mono_ns=monotonic_ns();
    }
    struct ReadyContext {
        m4x::ReadyGate gate;
        std::string peer,ice,server;
    };
    ReadyContext readiness_snapshot()const{
        ReadyContext context;
        context.gate.authenticated=options.authenticated;
        context.gate.dialog_focus=options.focus_ready&&options.focus_ready();
        context.gate.ice_completed=ice_state.load()==rtc::PeerConnection::IceState::Completed;
        context.gate.peer_connected=peer_state.load()==rtc::PeerConnection::State::Connected;
        context.gate.data_channel_open=channel_open.load()&&dc&&dc->isOpen();
        context.gate.server_session_initialized=server_session_initialized.load();
        context.gate.microphone_bound=microphone_bound.load();
        context.gate.microphone_capture_active=soft_reset_done.load()&&fresh_capture_ready.load()&&microphone_read_errors.load()==0;
        context.gate.opus_uplink_started=first_uplink_ms.load()>=0&&sent.load()>0;
        context.peer=peer_name(peer_state.load());context.ice=ice_name(ice_state.load());
        {
            std::lock_guard<std::mutex> lock(mutex);
            context.server=server_state.last_state;
        }
        context.gate.server_listening=context.server=="listening";
        return context;
    }
    void record_ready_event(const char *name,const ReadyContext &context,const std::string &reason={}){
        json event={{"event",name},{"monotonic_ns",monotonic_ns()},{"call_id",call_id},{"session_id",local_session_id},
            {"webrtc_state",context.peer},{"ice_state",context.ice},
            {"data_channel_open",context.gate.data_channel_open},{"dialog_focus",context.gate.dialog_focus},
            {"authenticated",context.gate.authenticated},{"server_session_initialized",context.gate.server_session_initialized},
            {"microphone_bound",context.gate.microphone_bound},{"microphone_capture_active",context.gate.microphone_capture_active},
            {"uplink_started",context.gate.opus_uplink_started},{"server_state",context.server}};
        if(!reason.empty())event["reason"]=reason;
        std::lock_guard<std::mutex> lock(ready_events_mutex);
        if(!ready_sound_source.empty())event["sound_source"]=ready_sound_source;
        if(ready_sound_events.size()<32)ready_sound_events.push_back(std::move(event));
    }
    void set_ready_sound_source(const std::string &source){
        std::lock_guard<std::mutex> lock(ready_events_mutex);ready_sound_source=source;
    }
    void load_ready_sound_config(){
        if(options.probe){ready_sound_enabled=false;return;}
        try{
            std::error_code ec;
            if(fs::exists(options.sound_config,ec)&&!ec){
                auto config=read_json(options.sound_config);
                if(!config.is_object()||config.value("schema",0)!=1)throw std::runtime_error("invalid_config");
                ready_sound_fallback=config.value("fallback_to_original",true);
                if(!config.contains("events")||!config["events"].is_object()||
                   !config["events"].contains("gpt_ready")||!config["events"]["gpt_ready"].is_object())
                    throw std::runtime_error("invalid_config");
                const auto &entry=config["events"]["gpt_ready"];
                ready_sound_enabled=entry.value("enabled",true);
                const int volume=entry.value("volume_percent",70);
                ready_sound_volume=static_cast<unsigned int>(std::clamp(volume,0,100));
                ready_sound_file=entry.value("file",std::string("gpt-ready-sound.wav"));
            }
            if(!ready_sound_enabled||ready_sound_volume==0)return;
            if(ready_sound_file=="original")return;
            fs::path name(ready_sound_file);
            if(name.empty()||name.is_absolute()||name.has_parent_path()||name.filename().string()!=ready_sound_file||
               name.extension()!=".wav"){
                ready_sound_load_error="invalid_file_name";return;
            }
            if(!ready_sound.load_pcm_wav(options.sound_directory/name,ready_sound_load_error))return;
        }catch(const std::exception &){
            ready_sound_enabled=true;ready_sound_fallback=true;ready_sound_volume=70;
            ready_sound_load_error="invalid_config";
        }
    }
    void start_ready_sound(const ReadyContext &context){
        if(ready_sound_attempted||options.probe)return;
        ready_sound_attempted=true;
        if(options.session_current&&!options.session_current()){
            ready_sound_skipped=true;record_ready_event("ready_sound_skipped",context,"superseded");return;
        }
        if(!ready_sound_enabled){
            ready_sound_skipped=true;record_ready_event("ready_sound_skipped",context,"disabled");return;
        }
        if(ready_sound_volume==0){
            ready_sound_skipped=true;record_ready_event("ready_sound_skipped",context,"volume_zero");return;
        }
        if(ready_sound_file=="original"){
            ready_sound.load_original_cue();set_ready_sound_source("original");
        }else if(!ready_sound_load_error.empty()){
            record_ready_event("ready_sound_error",context,ready_sound_load_error);
            if(!ready_sound_fallback){ready_sound_skipped=true;record_ready_event("ready_sound_skipped",context,"asset_unavailable");return;}
            ready_sound.load_original_cue();set_ready_sound_source("original_fallback");
        }else set_ready_sound_source("gpt_ready");
        ready_sound.start();
        if(!ready_sound.playing()){
            ready_sound_skipped=true;record_ready_event("ready_sound_skipped",context,"empty_asset");return;
        }
        sound_started_at=Clock::now();ready_sound_start_mono_ns=monotonic_ns(sound_started_at);ready_sound_started=true;open_cue_played=true;
        command_to_sound_start_ms=elapsed_ms(options.command_opened_at,sound_started_at);
        record_ready_event("ready_sound_start",context);
    }
    void maybe_start_ready_sound(){
        const auto context=readiness_snapshot();
        if(ready_latch.observe(context.gate)){
            ready_at=Clock::now();session_ready=true;
            command_to_ready_ms=elapsed_ms(options.command_opened_at,ready_at);
            record_ready_event("session_ready",context);
            if(options.connected)options.connected();
        }
        if(session_ready.load()&&!ready_sound_attempted)start_ready_sound(context);
    }
    void finish_ready_sound(const std::string &reason){
        if(ready_events_finalized.exchange(true))return;
        const auto context=readiness_snapshot();
        if(ready_sound_started&&!ready_sound_finished){
            ready_sound.cancel();ready_sound_end_pending=false;ready_sound_end_mono_ns=monotonic_ns();
            record_ready_event("ready_sound_cancelled",context,reason.empty()?"session_closed":reason);
        }else if(!ready_sound_attempted&&!options.probe){
            ready_sound_attempted=true;ready_sound_skipped=true;
            record_ready_event("ready_sound_skipped",context,reason.empty()?"not_ready":reason);
        }
    }

    void time_first(std::atomic<int> &milestone)const{
        if(milestone.load()!=-1)return;
        int empty=-1;
        const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-call_start);
        milestone.compare_exchange_strong(empty,static_cast<int>(elapsed.count()));
    }
    void time_first_ns(std::atomic<int64_t> &milestone)const{
        int64_t empty=-1;
        milestone.compare_exchange_strong(empty,monotonic_ns());
    }
    void mark_assistant_response(){
        time_first_ns(first_gpt_response_mono_ns);assistant_seen=true;
    }
    void clear_stale_microphone_queue(int fd){
        constexpr unsigned int max_drain_packets=8192;
        short block[160];unsigned int drained=0;
        while(drained<max_drain_packets){
            const auto count=recv(fd,block,sizeof(block),MSG_DONTWAIT);
            if(count<0){if(errno==EINTR)continue;if(errno==EAGAIN||errno==EWOULDBLOCK)break;
                ++microphone_read_errors;throw std::runtime_error("microphone_stale_queue_read_failed");}
            ++drained;++stale_pcm_packets;
            if(count>0)stale_pcm_samples+=static_cast<unsigned int>(count/sizeof(short));
        }
        if(drained==max_drain_packets){
            for(;;){
                const auto pending=recv(fd,block,sizeof(block),MSG_DONTWAIT|MSG_PEEK);
                if(pending>=0){stale_pcm_drain_limit_hit=true;throw std::runtime_error("microphone_stale_queue_limit");}
                if(errno==EINTR)continue;
                if(errno==EAGAIN||errno==EWOULDBLOCK)break;
                ++microphone_read_errors;throw std::runtime_error("microphone_stale_queue_read_failed");
            }
        }
    }
    std::map<int,unsigned int> sample_sizes;
    std::map<int,unsigned int> timestamp_steps;uint32_t last_timestamp=0;
    uint32_t source_ssrc=0;bool have_timestamp=false;
    json identity=json::object();
    json identity_shapes=json::object();
    void publish(const json &values){
        std::lock_guard<std::mutex> lock(callback_mutex);
        if(accept_updates&&options.update){
#ifdef ALISA_TRANSPORT_STUDY
            auto start=Clock::now();
#endif
            options.update(values);
#ifdef ALISA_TRANSPORT_STUDY
            max_publish_us=std::max(max_publish_us.load(),static_cast<unsigned int>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count()));
#endif
        }
    }
    void relay_text(const std::string &text){
        if(!dc||!dc->isOpen())throw std::runtime_error("voice_not_connected");
        json message={{"id",random_id()},{"author",{{"role","user"}}},
            {"create_time",std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count()},
            {"content",{{"content_type","text"},{"parts",json::array({text})}}},
            {"metadata",{{"serialization_metadata",{{"custom_symbol_offsets",json::array()}}}}},
            {"clientMetadata",{{"isOptimistic",true}}}};
        dc->send(json{{"type","data_message"},{"data",json{{"type","relay_message"},{"payload",{{"type","relay_message"},{"message",message}}}}.dump()}}.dump());
    }
    void data_message(const std::string &raw){
        if(raw.size()>256*1024)return;
        try{
            json obj=json::parse(raw);
            if(obj.value("type",std::string())=="data_message"&&obj.contains("data"))obj=json::parse(obj["data"].get<std::string>());
            const std::string kind=obj.value("type",std::string("unknown"));
            record_server_vad(kind);
            record_server_audio_event(kind);
            json payload=obj.contains("payload")&&obj["payload"].is_object()?obj["payload"]:obj;
            json updates=json::object();
            {
                std::lock_guard<std::mutex> lock(mutex);
                if(event_types.size()<64)++event_types[kind];
                if(kind=="goodbye")time_first(goodbye_ms);
                if(server_state.receive(kind,payload)){
                    if(kind=="goodbye")set_session_end("server_goodbye","server");
                    else set_session_end("server_error_event","server");
                    failed=true;changed.notify_all();return;
                }
                if(options.probe&&options.probe_pcm.empty()){
                    std::function<void(const json &,const std::string &,int)> scan;
                    scan=[&](const json &node,const std::string &path,int depth){
                        if(depth>5||!node.is_object())return;
                        for(auto &[key,value]:node.items()){
                            if(key.find("conversation")!=std::string::npos||key.find("parent_message")!=std::string::npos)
                                identity_shapes[kind+path+"/"+key]={{"type",value.type_name()},{"length",value.is_string()?value.get<std::string>().size():0}};
                            if(value.is_object())scan(value,path+"/"+key,depth+1);
                        }
                    };scan(obj,"",0);
                }
                if(kind=="startup_telemetry"||kind=="conversation_update"){
                    if(payload.contains("conversation_id")&&!options.conversation_id.empty()&&
                       payload["conversation_id"]!=options.conversation_id){failed=true;return;}
                    for(const char *key:{"conversation_id","parent_message_id","voice_session_id"})
                        if(payload.contains(key)&&payload[key].is_string()&&payload[key].get<std::string>().size()<128){
                            identity[key]=payload[key];updates[key]=payload[key];
                        }
                }
                if(kind=="chat_message_delta"&&payload.contains("delta")){
                    auto delta=payload["delta"];
                    const bool check_caption=options.probe&&(options.probe_pcm.empty()||first_speech_ms.load()>=0);
                    if(delta.contains("v")&&delta["v"].is_object()&&delta["v"].contains("conversation_id")&&delta["v"]["conversation_id"].is_string()){
                        auto value=delta["v"]["conversation_id"];
                        if(!options.conversation_id.empty()&&value!=options.conversation_id){failed=true;return;}
                        identity["conversation_id"]=value;updates["conversation_id"]=value;
                    }
                    if(delta.contains("v")&&delta["v"].is_object()&&delta["v"].contains("message")){
                        auto msg=delta["v"]["message"];
                        if(msg.contains("author"))caption_role=msg["author"].value("role",std::string());
                        if(caption_role=="assistant")mark_assistant_response();
                        if(msg.contains("id")&&(caption_role=="assistant"||caption_role=="user")){
                            identity["parent_message_id"]=msg["id"];updates["parent_message_id"]=msg["id"];
                        }
                        if(check_caption&&caption_role=="assistant"&&msg.contains("content")){
                            auto content=msg["content"];
                            if(content.contains("parts")&&content["parts"].is_array())
                                for(auto &part:content["parts"])if(probe_caption.size()<2048){
                                    if(part.is_string())probe_caption+=part.get<std::string>();
                                    else if(part.is_object())for(const char *key:{"text","content","transcript"})
                                        if(part.contains(key)&&part[key].is_string()){probe_caption+=part[key].get<std::string>();break;}
                                }
                        }
                    }else if(check_caption&&caption_role=="assistant"&&delta.contains("v")&&delta["v"].is_array()){
                        for(auto &operation:delta["v"]){
                            if(!operation.is_object()||operation.value("o",std::string())!="append")continue;
                            auto path=operation.value("p",std::string());
                            if(path.rfind("/message/content/parts/",0)==0&&path.size()>5&&path.substr(path.size()-5)=="/text"&&
                               operation.contains("v")&&operation["v"].is_string()&&probe_caption.size()<2048)
                                probe_caption+=operation["v"].get<std::string>();
                        }
                    }else if(check_caption&&caption_role=="assistant"&&delta.contains("v")&&delta["v"].is_string()&&probe_caption.size()<2048)
                        probe_caption+=delta["v"].get<std::string>();
                    probe_reply_match=probe_caption.find(options.expected_reply)!=std::string::npos;
                }
                if(kind.find("audio_transcript")!=std::string::npos)mark_assistant_response();
            }
            if(!updates.empty())publish(updates);
        }catch(const std::exception &){/* Unknown forward-compatible event; never log contents. */}
    }
    void receive_rtp(const rtc::binary &data){
        if(data.size()<12)return;
        const auto *p=reinterpret_cast<const unsigned char *>(data.data());
        if((p[0]>>6)!=2||(p[1]>=192&&p[1]<=223))return;
        size_t offset=12+4*(p[0]&15),end=data.size();
        if(offset>end)return;
        if(p[0]&16){if(offset+4>end)return;size_t length=(p[offset+2]*256u+p[offset+3])*4u;offset+=4+length;if(offset>end)return;}
        if(p[0]&32){if(!p[end-1]||p[end-1]>end-offset)return;end-=p[end-1];}
        if(end<=offset||end-offset>4096)return;
        uint32_t timestamp=(uint32_t(p[4])<<24)|(uint32_t(p[5])<<16)|(uint32_t(p[6])<<8)|p[7];
        uint32_t ssrc=(uint32_t(p[8])<<24)|(uint32_t(p[9])<<16)|(uint32_t(p[10])<<8)|p[11];
        auto now=Clock::now();
        std::lock_guard<std::mutex> lock(mutex);
#ifdef ALISA_TRANSPORT_STUDY
        max_receive_lock_us=std::max(max_receive_lock_us.load(),static_cast<unsigned int>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-now).count()));
#endif
        if(now<quiet_until)return;
        if(have_timestamp&&source_ssrc==ssrc&&timestamp_steps.size()<32)++timestamp_steps[static_cast<int32_t>(timestamp-last_timestamp)];
        last_timestamp=timestamp;source_ssrc=ssrc;have_timestamp=true;
        int duration=opus_packet_get_nb_samples(p+offset,static_cast<int>(end-offset),48000);
#ifdef ALISA_USE_NETEQ
        if(duration<=0||duration>5760)return;
        alisa_neteq_insert(neteq.get(),uint16_t(p[2]*256u+p[3]),timestamp,ssrc,p+offset,end-offset);
        ++sample_sizes[duration];
#endif
        playout.push(timestamp,ssrc,std::vector<unsigned char>(p+offset,p+end),duration,
            std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count());
    }
    void init(){
        auto weak=weak_from_this();
        rtc::Configuration config;
        // In VPN mode use the TUN's IPv4 socket. A dual-stack wildcard also
        // gathers IPv6 STUN candidates when the tunnel has no IPv6 egress,
        // delaying completion beyond the signalling deadline.
        if(const char *address=getenv("ALISA_ICE_BIND_ADDRESS"))
            if(*address)config.bindAddress=address;
        // Optional workaround from the Mini 1 port (ElectWRT, PR #6).
        // Preserve default STUN; bypass only when explicitly configured for the network.
        const char *disable_stun=getenv("ALISA_DISABLE_STUN");
        if(!(disable_stun&&std::string(disable_stun)=="1"))
            config.iceServers.emplace_back("stun:stun.l.google.com:19302");
        config.disableAutoNegotiation=true;config.mtu=1200;config.maxMessageSize=256*1024;
        pc=std::make_shared<rtc::PeerConnection>(config);
        resource_diagnostics->event("peer_connection_created");
        pc->onGatheringStateChange([weak](rtc::PeerConnection::GatheringState state){
            if(auto self=weak.lock())if(state==rtc::PeerConnection::GatheringState::Complete){self->gathered=true;self->changed.notify_all();}
        });
        pc->onStateChange([weak](rtc::PeerConnection::State state){
            if(auto self=weak.lock()){
                self->peer_state=state;
                if(state==rtc::PeerConnection::State::Connected)self->resource_diagnostics->event("peer_connected");
                if(state==rtc::PeerConnection::State::Closed)self->resource_diagnostics->event("peer_state_closed");
                if(state==rtc::PeerConnection::State::Failed||state==rtc::PeerConnection::State::Closed){self->failed=true;self->changed.notify_all();}
            }
        });
        pc->onIceStateChange([weak](rtc::PeerConnection::IceState state){
            if(auto self=weak.lock()){self->ice_state=state;self->changed.notify_all();}
        });
        rtc::Description::Audio audio("0",rtc::Description::Direction::SendRecv);
        audio.addOpusCodec(111,"minptime=10;useinbandfec=1");audio.addAttribute("ptime:20");
        uint32_t ssrc=0;RAND_bytes(reinterpret_cast<unsigned char *>(&ssrc),sizeof(ssrc));
        audio.addSSRC(ssrc,"alisa","alisa","audio0");
        track=pc->addTrack(audio);
        resource_diagnostics->event("audio_track_created");
        rtp_config=std::make_shared<rtc::RtpPacketizationConfig>(ssrc,"alisa",111,48000);
        auto packetizer=std::make_shared<rtc::OpusRtpPacketizer>(rtp_config);
        transport_diagnostics=std::make_shared<M4TransportDiagnostics>(ssrc);
        packetizer->addToChain(std::make_shared<rtc::RtcpSrReporter>(rtp_config));
#ifdef ALISA_TRANSPORT_STUDY
        transport_study_audit=std::make_shared<TransportAudit>(ssrc,options.correct_receiver_reports);
        transport_study_audit->set_native_diagnostics(transport_diagnostics);
        packetizer->addToChain(transport_study_audit);
#else
        packetizer->addToChain(std::make_shared<M4AuditedRtcpReceivingSession>(transport_diagnostics));
#endif
        track->setMediaHandler(packetizer);
        track->onMessage([weak](rtc::binary data){if(auto self=weak.lock())self->receive_rtp(data);},nullptr);
        rtc::DataChannelInit dc_config;dc_config.negotiated=true;dc_config.id=0;
        dc=pc->createDataChannel("oai-events",dc_config);
        resource_diagnostics->event("data_channel_created");
        dc->onOpen([weak]{if(auto self=weak.lock()){
            self->time_first(self->channel_open_ms);self->channel_open=true;self->changed.notify_all();
            self->resource_diagnostics->event("data_channel_open");
        }});
        dc->onMessage(nullptr,[weak](std::string raw){if(auto self=weak.lock())self->data_message(raw);});
        pc->setLocalDescription();
    }
public:
    explicit VoiceCall(CallOptions settings):options(std::move(settings)),call_id(random_id()),local_session_id(random_id()){
        resource_diagnostics->event("call_object_created");resource_diagnostics->snapshot("before_call_resources");
        load_ready_sound_config();
#ifdef ALISA_USE_NETEQ
        neteq.reset(alisa_neteq_create(80,600,-1));if(!neteq)throw std::runtime_error("neteq_init_failed");
        resource_diagnostics->event("neteq_created");
#endif
    }
    void stop(const std::string &reason="stop_requested",const std::string &initiator="native_runtime"){
        set_session_end(reason,initiator);stop_requested=true;changed.notify_all();std::lock_guard<std::mutex> lock(callback_mutex);accept_updates=false;
    }
    std::string diagnostic_call_id()const{return call_id;}
    std::string diagnostic_session_id()const{return local_session_id;}
    std::shared_ptr<CallResourceDiagnostics> resource_lifecycle_handle()const{return resource_diagnostics;}
    void finish(const std::string &reason){finish_ready_sound(reason);}
    bool speaking()const{return is_speaking;}
    void check(){relay_text("Проверка автономного клиента на колонке. Ответь только: автономный режим готов.");}
    void interrupt(){
        ++interruptions;
        flush_output=true;
        {std::lock_guard<std::mutex> lock(mutex);quiet_until=Clock::now()+std::chrono::milliseconds(150);}
        if(dc&&dc->isOpen())dc->send(json{{"type","data_message"},{"data",json{{"type","action_request"},{"payload",{{"action","stop_speaking"}}}}.dump()}}.dump());
    }
    json stats(){
        std::unique_lock<std::mutex> lock(mutex);
        json result={{"received",playout.received},{"late",playout.late},{"concealed",playout.concealed},
            {"sent",sent.load()},{"decoded",decoded.load()},{"nonzero",nonzero.load()},
            {"audible_blocks",audible_blocks.load()},
            {"microphone_frames",microphone_frames.load()},{"microphone_nonzero",microphone_nonzero.load()},{"muted_frames",muted_frames.load()},
            {"microphone_bound",microphone_bound.load()},{"microphone_read_errors",microphone_read_errors.load()},
            {"channel_open",channel_open.load()},{"assistant_text_seen",assistant_seen.load()},
            {"probe_reply_match",probe_reply_match.load()},{"event_types",event_types},
            {"sample_sizes",sample_sizes},{"timestamp_steps",timestamp_steps},{"ssrc_changes",playout.source_changes},
            {"clock_resets",playout.resets},{"idle_restarts",playout.idle_restarts},
            {"rebuffers",playout.rebuffers},
            {"interruptions",interruptions.load()},{"starvation_events",starvation_events.load()},
            {"starvation_blocks",starvation_blocks.load()},{"speech_gap_blocks",speech_gap_blocks.load()},
            {"tempo_blocks",tempo_blocks.load()},{"tempo_permille",tempo_permille.load()},
            {"minimum_tempo_permille",minimum_tempo_permille.load()},{"reserve_ms",reserve_ms.load()},
            {"max_render_us",max_render_us.load()},{"alsa_underruns",alsa_underruns.load()},
            {"audio_pipeline_revision",4},
            {"queue_packets",playout.depth()},{"queue_high_water",playout.high_water},{"queue_overflow",playout.overflow},
            {"max_arrival_gap_ms",playout.maximum_gap_us/1000},{"max_ahead_ms",playout.maximum_ahead_samples/48},
            {"jitter_ms",static_cast<int>(playout.jitter_us/1000)},{"prefill_ms",playout.target_ms()},
            {"loop_overruns",loop_overruns.load()},{"max_encode_us",max_encode_us.load()},{"max_write_us",max_write_us.load()},
            {"open_cue_played",open_cue_played.load()},
            {"identity_shapes",identity_shapes},{"rss_kib",rss_kib()}};
        result["server_close"]=server_state.close;result["last_server_state"]=server_state.last_state;
        result["call_id"]=call_id;result["session_id"]=local_session_id;
        lock.unlock();
        result["session_ready"]=session_ready.load();
        result["server_session_initialized"]=server_session_initialized.load();
        result["ready_sound"]={{"enabled",ready_sound_enabled},{"volume_percent",ready_sound_volume},
            {"attempted",ready_sound_attempted.load()},{"started",ready_sound_started.load()},
            {"finished",ready_sound_finished.load()},{"skipped",ready_sound_skipped.load()},
            {"cancelled",ready_sound_cancelled.load()}};
        {std::lock_guard<std::mutex> events_lock(ready_events_mutex);
            result["ready_sound_events"]=ready_sound_events;
            result["ready_sound"]["source"]=ready_sound_source.empty()?json(nullptr):json(ready_sound_source);
        }
        result["ready_timing_ms"]={{"command_to_ready",command_to_ready_ms.load()},
            {"command_to_sound_start",command_to_sound_start_ms.load()},
            {"sound_duration",sound_duration_ms.load()},
            {"previous_session_end_to_open",options.previous_session_end?
                elapsed_ms(*options.previous_session_end,options.command_opened_at):-1}};
        const auto interval_count=microphone_interval_count.load(std::memory_order_acquire);
        const auto interval_begin=interval_count>200?interval_count-200:0;
        json intervals=json::array();
        for(uint32_t i=interval_begin;i<interval_count;++i){
            const auto &item=microphone_intervals[i];
            const auto level=[](uint64_t squares,uint32_t samples,uint16_t peak){
                const double rms=samples?std::sqrt(static_cast<double>(squares)/samples):0.0;
                return json{{"rms",rms},{"rms_dbfs",20.0*std::log10(std::max(rms/32768.0,1e-6))},
                    {"peak",peak},{"peak_dbfs",20.0*std::log10(std::max(static_cast<double>(peak)/32768.0,1e-6))},
                    {"samples",samples}};
            };
            intervals.push_back({{"interval_index",i+1},{"monotonic_ns",item.monotonic_ns},
                {"interval_start_monotonic_ns",item.interval_start_monotonic_ns},{"call_id",call_id},
                {"session_id",local_session_id},{"audio_duration_ms",100},
                {"ready_sound_phase",item.sound_phase==0?"before":item.sound_phase==1?"during":"after"},
                {"ready_sound_overlap_ms",item.sound_overlap_ms},
                {"vqe_output",level(item.vqe_sum_squares,item.samples,item.vqe_peak)},
                {"pre_opus",level(item.opus_sum_squares,item.samples,item.opus_peak)}});
        }
        result["capture_soft_reset"]={{"duration_ms",1000},{"done",soft_reset_done.load()},{"elapsed_ms",soft_reset_elapsed_ms.load()},{"discarded_samples",soft_reset_discarded_samples.load()},{"fresh_capture_ready",fresh_capture_ready.load()}};
        result["capture_pipeline_diagnostics"]={
            {"capture_datagram_samples",capture_datagram_samples.load()},
            {"capture_datagram_bytes",capture_datagram_bytes.load()},
            {"capture_empty_reads",capture_empty_reads.load()},
            {"capture_odd_datagrams",capture_odd_datagrams.load()},
            {"capture_queue_discarded_samples",capture_queue_discarded_samples.load()},
            {"capture_zero_fill_samples",capture_zero_fill_samples.load()},
            {"capture_input_blocks",capture_input_blocks.load()},
            {"capture_raw_sum_squares",capture_raw_sum_squares.load()},
            {"capture_raw_samples",capture_raw_samples.load()},
            {"capture_raw_peak",capture_raw_peak.load()},
            {"capture_queue_high_water",capture_queue_high_water.load()}};
        result["microphone_interval_total"]=interval_count;
        result["microphone_interval_first_index"]=interval_begin+1;
        result["microphone_level_intervals"]=std::move(intervals);
        {std::lock_guard<std::mutex> diagnostic_lock(diagnostic_mutex);
            result["server_vad_events"]=server_vad_events;
            result["server_audio_events"]=server_audio_events;
            result["session_end"]={{"reason",session_end_reason.empty()?"unknown":session_end_reason},
                {"initiator",session_end_initiator.empty()?"unknown":session_end_initiator},{"monotonic_ns",session_end_mono_ns}};}
        result["milestones_ms"]={{"channel_open",channel_open_ms.load()},{"first_mic_frame",first_mic_ms.load()},
            {"first_uplink",first_uplink_ms.load()},{"first_nonzero_uplink",first_speech_ms.load()},
            {"goodbye",goodbye_ms.load()}};
        result["capture_timestamps_monotonic_ns"]={{"microphone_socket_created",microphone_socket_created_mono_ns.load()},
            {"first_pcm",first_pcm_mono_ns.load()},{"first_nonzero_pcm",first_nonzero_pcm_mono_ns.load()},
            {"first_gpt_response",first_gpt_response_mono_ns.load()}};
        result["capture_queue_cleanup"]={{"stale_packets_discarded",stale_pcm_packets.load()},
            {"stale_samples_discarded",stale_pcm_samples.load()},{"drain_limit_hit",stale_pcm_drain_limit_hit.load()}};
        result["uplink_rejected"]=uplink_rejected.load();
        const auto min_payload=opus_payload_min.load();
        result["opus_encode_diagnostics"]={{"sample_rate_hz",16000},{"channels",1},{"frame_samples",320},
            {"frame_duration_ms",20},{"encode_calls",opus_encode_calls.load()},
            {"positive_results",opus_encoded_frames.load()},{"zero_results",opus_zero_outputs.load()},
            {"negative_results",opus_encode_errors.load()},{"encoded_payload_bytes_total",opus_encoded_bytes.load()},
            {"payload_bytes_min",min_payload==std::numeric_limits<unsigned int>::max()?json(nullptr):json(min_payload)},
            {"payload_bytes_max",opus_payload_max.load()}};
        result["track_send_diagnostics"]={{"send_attempts",sent.load()},{"accepted_by_track_api",send_accepted.load()},
            {"rejected_by_track_api",uplink_rejected.load()},
            {"note","accepted_by_track_api_is_not_remote_delivery_confirmation"}};
        result["transport_diagnostics"]=transport_diagnostics?transport_diagnostics->stats():json{{"status","unavailable"}};
        auto sctp_stats=json{{"scope","SCTP data channel transport only; not RTP"},
            {"bytes_sent",pc?json(pc->bytesSent()):json(nullptr)},
            {"bytes_received",pc?json(pc->bytesReceived()):json(nullptr)},
            {"rtt_ms",nullptr}};
        if(pc){auto rtt=pc->rtt();if(rtt)sctp_stats["rtt_ms"]=rtt->count();}
        result["transport_diagnostics"]["libdatachannel_sctp_stats"]=std::move(sctp_stats);
        result["resource_lifecycle"]=resource_diagnostics->value();
        if(options.probe){
            result["probe_input"]=options.probe_pcm.empty()?"text":"pcm";
            result["probe_pcm_frames_sent"]=probe_pcm_sent.load();
            result["probe_pcm_frames_expected"]=(options.probe_pcm.size()+319)/320;
            if(!options.probe_pcm.empty())result["probe_answer_blocks"]=probe_answer_blocks.load();
        }
        result["connection"]={{"ice_state",ice_name(ice_state.load())},{"peer_state",peer_name(peer_state.load())},
            {"gathered",gathered.load()},{"data_channel_open",channel_open.load()}};
        if(options.probe)result["rtp_timing"]=playout.timing();
#ifdef ALISA_USE_NETEQ
        AlisaNetEqStats n{};alisa_neteq_stats(neteq.get(),&n);
        result["audio_engine"]="WebRTC NetEq";result["audio_pipeline_revision"]=5;
        result["neteq"]={{"packets",n.packets},{"insert_errors",n.insert_errors},{"render_errors",n.render_errors},
            {"total_samples",n.total_samples},{"concealed_samples",n.concealed_samples},{"silent_concealed_samples",n.silent_concealed_samples},
            {"concealment_events",n.concealment_events},{"inserted_samples",n.inserted_samples},{"removed_samples",n.removed_samples},
            {"discarded_packets",n.discarded_packets},{"buffer_flushes",n.buffer_flushes},
            {"current_delay_ms",n.current_delay_ms},{"target_delay_ms",n.target_delay_ms},
            {"mean_delay_ms",n.emitted_samples?double(n.delay_sum_ms)/n.emitted_samples:0.0},
            {"interruption_count",n.interruption_count},{"interruption_duration_ms",n.interruption_duration_ms}};
        for(const char *key:{"late","concealed","rebuffers","queue_packets","queue_high_water","queue_overflow","prefill_ms","max_ahead_ms", "tempo_blocks","tempo_permille","minimum_tempo_permille","starvation_events","starvation_blocks","speech_gap_blocks"})result.erase(key);
        result["render_failure_events"]=starvation_events.load();result["render_failure_blocks"]=starvation_blocks.load();
        result["rendered_blocks"]=decoded.load();result.erase("decoded");
        result["packet_sample_sizes"]=sample_sizes;result.erase("sample_sizes");
#else
        result["audio_engine"]="Sonic PI";
#endif
#ifdef ALISA_TRANSPORT_STUDY
        result["normal_speed"]=options.normal_speed;result["max_receive_lock_us"]=max_receive_lock_us.load();
        result["max_publish_us"]=max_publish_us.load();
        if(options.probe&&transport_study_audit)result["transport_study"]=transport_study_audit->stats();
#endif
        return result;
    }
    json run(const json &auth){
        SocketOwner input_owner;
        input_owner.on_release=[audit=resource_diagnostics]{audit->event("microphone_socket_closed_and_unlinked");};
        if(!options.probe&&!options.microphone.empty()){
            resource_diagnostics->event("microphone_socket_create_attempt");
            input_owner.fd=socket(AF_UNIX,SOCK_DGRAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);
            sockaddr_un addr{};addr.sun_family=AF_UNIX;
            if(input_owner.fd<0||options.microphone.size()>=sizeof(addr.sun_path))throw std::runtime_error("microphone_setup_failed");
            input_owner.path=options.microphone;
            std::memcpy(addr.sun_path,options.microphone.c_str(),options.microphone.size()+1);
            unlink(addr.sun_path);
            if(bind(input_owner.fd,reinterpret_cast<sockaddr *>(&addr),sizeof(addr))<0)throw std::runtime_error("microphone_bind_failed");
            microphone_socket_created_mono_ns=monotonic_ns();microphone_bound=true;
            resource_diagnostics->event("microphone_socket_bound");
        }
        init();
        {
            std::unique_lock<std::mutex> lock(mutex);
            if(!changed.wait_for(lock,std::chrono::seconds(12),[&]{return gathered||failed||stop_requested||stopping;}))throw std::runtime_error("ice_gather_timeout");
        }
        if(failed||stop_requested||stopping){std::lock_guard<std::mutex> lock(mutex);
            throw std::runtime_error(server_state.error.empty()?"call_cancelled":server_state.error);}
        std::string sid=options.voice_session_id.empty()?random_id():options.voice_session_id;
        std::transform(sid.begin(),sid.end(),sid.begin(),[](unsigned char c){return std::toupper(c);});
        {std::lock_guard<std::mutex> lock(mutex);identity["voice_session_id"]=sid;}
        publish({{"voice_session_id",sid}});
        json session={{"backend_reasoning_effort","instant"},{"language_code","ru-RU"},
            {"requested_default_model",""},{"voice",options.voice},{"voice_session_id",sid},
            {"voice_status_request_id",sid},{"timezone_offset_min",-300},{"timezone","Asia/Yekaterinburg"},
            {"voice_mode","wingman"},{"model_slug",""},{"model_slug_advanced",""},
            {"client_tools",json::array()},{"history_and_training_disabled",false},
            {"conversation_mode",{{"kind","primary_assistant"}}},{"enable_message_streaming",true}};
        if(!options.conversation_id.empty())session["conversation_id"]=options.conversation_id;
        if(!options.parent_message_id.empty())session["parent_message_id"]=options.parent_message_id;
        auto answer=exchange_sdp(auth,std::string(*pc->localDescription()),session,&stop_requested);
        pc->setRemoteDescription(rtc::Description(answer,"answer"));
        // A successful OpenAI Realtime SDP answer initializes the server-side session.
        server_session_initialized=true;
        {
            std::unique_lock<std::mutex> lock(mutex);
            if(!changed.wait_for(lock,std::chrono::seconds(20),[&]{return channel_open||failed||stop_requested||stopping;}))throw std::runtime_error("webrtc_connect_timeout");
        }
        if(failed||stop_requested||stopping){std::lock_guard<std::mutex> lock(mutex);
            throw std::runtime_error(server_state.error.empty()?"call_cancelled":server_state.error);}
        int error=0;
        auto encoder_deleter=[audit=resource_diagnostics](OpusEncoder *value){
            if(value)opus_encoder_destroy(value);audit->event("opus_encoder_released");
        };
        std::unique_ptr<OpusEncoder,decltype(encoder_deleter)> encoder(
            opus_encoder_create(16000,1,OPUS_APPLICATION_VOIP,&error),encoder_deleter);
        if(!encoder||error){resource_diagnostics->event("opus_encoder_init_failed");throw std::runtime_error("codec_init_failed");}
        resource_diagnostics->event("opus_encoder_created");
#ifndef ALISA_USE_NETEQ
        auto decoder_deleter=[audit=resource_diagnostics](OpusDecoder *value){
            if(value)opus_decoder_destroy(value);audit->event("opus_decoder_released");
        };
        std::unique_ptr<OpusDecoder,decltype(decoder_deleter)> decoder(
            opus_decoder_create(48000,2,&error),decoder_deleter);
        if(!decoder||error){resource_diagnostics->event("opus_decoder_init_failed");throw std::runtime_error("codec_init_failed");}
        resource_diagnostics->event("opus_decoder_created");
#endif
        opus_encoder_ctl(encoder.get(),OPUS_SET_BITRATE(32000));opus_encoder_ctl(encoder.get(),OPUS_SET_COMPLEXITY(4));
        opus_encoder_ctl(encoder.get(),OPUS_SET_INBAND_FEC(1));opus_encoder_ctl(encoder.get(),OPUS_SET_PACKET_LOSS_PERC(10));
        PcmOutput output(options.device.c_str(),[audit=resource_diagnostics]{audit->event("alsa_output_resources_released");});
        resource_diagnostics->event("alsa_output_opened");
        {
            // Serialize initial readiness with goodbye before the live audio loop.
            std::lock_guard<std::mutex> lock(mutex);
            if(!server_state.can_start_audio(failed||stop_requested||stopping))
                throw std::runtime_error(server_state.error.empty()?"call_cancelled":server_state.error);
        }
        if(input_owner.fd>=0)clear_stale_microphone_queue(input_owner.fd);
        auto start=Clock::now(),tick=start;
        bool asked=false;bool starving=false;
#ifndef ALISA_USE_NETEQ
        SpeechTempo tempo;bool tail_flushed=false;
#endif
        std::deque<short> microphone;
        ProbeAudio probe_audio(options.probe_pcm);
        auto last_speech=Clock::time_point::min(),mute_check=Clock::time_point::min();float gain=1.995262f;unsigned int silence=0;
        bool microphone_allowed=false;
        const auto reset_started=Clock::now();
        const bool reset_enabled=input_owner.fd>=0&&!options.probe;
        if(reset_enabled){
            // Require explicit local opt-in for this device-specific experiment.
            const char *enabled=std::getenv("M4_CAPTURE_SOFT_RESET_MINI2");
            if(!enabled||std::string(enabled)!="1")throw std::runtime_error("capture_soft_reset_mini2_opt_in_required");
        }
        if(!reset_enabled)soft_reset_done=true;
        while(!stop_requested&&!stopping&&!failed){
            if(flush_output.exchange(false)){
                std::lock_guard<std::mutex> lock(mutex);playout.clear();starving=false;
#ifdef ALISA_USE_NETEQ
                alisa_neteq_flush(neteq.get());
#else
                tempo.clear();tail_flushed=false;opus_decoder_ctl(decoder.get(),OPUS_RESET_STATE);
#endif
                is_speaking=false;last_speech=Clock::time_point::min();
            }
            if(Clock::now()-tick>std::chrono::milliseconds(30)){tick=Clock::now();++loop_overruns;}
            int16_t in[320]{};unsigned char encoded[400];
            if(input_owner.fd>=0){
                // Mini 2 experiment: physical GPIO414 is authoritative; unknown is closed.
                // Read before accepting any microphone samples; never write a GPIO or mixer.
                if(mute_check==Clock::time_point::min()||Clock::now()-mute_check>std::chrono::milliseconds(100)){
                    mute_check=Clock::now();microphone_allowed=false;
                    std::ifstream gpio("/sys/kernel/debug/gpio");std::string line;
                    unsigned int matches=0;bool high=false;
                    while(std::getline(gpio,line)){
                        std::istringstream words(line);std::string word;
                        if(!(words>>word)||word!="gpio-414")continue;
                        ++matches;
                        const auto close=line.find(')');
                        if(close==std::string::npos)continue;
                        std::istringstream tail(line.substr(close+1));
                        std::string direction,level;
                        if(tail>>direction>>level)high=direction=="in"&&level=="hi";
                    }
                    microphone_allowed=matches==1&&high;
                }
                if(!microphone_allowed){microphone.clear();fresh_capture_ready=false;}
                if(reset_enabled&&!soft_reset_done.load()&&Clock::now()-reset_started>=std::chrono::milliseconds(1000)){
                    microphone.clear();
                    clear_stale_microphone_queue(input_owner.fd);
                    if(opus_encoder_ctl(encoder.get(),OPUS_RESET_STATE)!=OPUS_OK)
                        throw std::runtime_error("capture_soft_reset_failed");
                    soft_reset_elapsed_ms=static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-reset_started).count());
                    soft_reset_done=true;
                }
                const bool accept_capture=microphone_allowed&&soft_reset_done.load();
                bool fresh_packet=false;
                short block[160];
                for(int i=0;i<16;++i){auto count=recv(input_owner.fd,block,sizeof(block),MSG_DONTWAIT);
                    if(count<0&&errno!=EAGAIN&&errno!=EWOULDBLOCK&&errno!=EINTR)++microphone_read_errors;
                    if(count<=0){++capture_empty_reads;break;}
                    if(!accept_capture){if(!soft_reset_done.load())soft_reset_discarded_samples+=static_cast<uint64_t>(count/sizeof(short));continue;}
                    if(count%sizeof(short)) {++capture_odd_datagrams;continue;}
                    fresh_packet=true;
                    ++microphone_frames;
                    capture_datagram_bytes+=static_cast<uint64_t>(count);
                    capture_datagram_samples+=static_cast<uint64_t>(count/sizeof(short));
                    uint64_t raw_power=0;unsigned int raw_peak=0;
                    for(size_t j=0;j<static_cast<size_t>(count)/sizeof(short);++j){
                        const int x=block[j];raw_power+=static_cast<uint64_t>(x*x);
                        raw_peak=std::max(raw_peak,static_cast<unsigned int>(std::abs(x)));
                    }
                    capture_raw_sum_squares+=raw_power;
                    capture_raw_samples+=static_cast<uint64_t>(count/sizeof(short));
                    capture_raw_peak=std::max(capture_raw_peak.load(),raw_peak);
                    time_first(first_mic_ms);
                    time_first_ns(first_pcm_mono_ns);
                    if(std::any_of(block,block+count/sizeof(short),[](short sample){return sample!=0;}))
                        time_first_ns(first_nonzero_pcm_mono_ns);
                    for(int j=0;j<count/2;++j)microphone.push_back(block[j]);
                }
                capture_queue_high_water=std::max(capture_queue_high_water.load(),static_cast<unsigned int>(microphone.size()));
                while(microphone.size()>640){microphone.pop_front();++capture_queue_discarded_samples;}
                ++capture_input_blocks;
                capture_zero_fill_samples+=320-std::min<size_t>(320,microphone.size());
                for(int i=0;i<320&&!microphone.empty();++i){in[i]=microphone.front();microphone.pop_front();}
                short vqe_output[320];std::copy(std::begin(in),std::end(in),std::begin(vqe_output));
                if(!microphone_allowed){std::fill(std::begin(in),std::end(in),0);++muted_frames;}
                else if(!soft_reset_done.load())std::fill(std::begin(in),std::end(in),0);
                else for(short value:in)if(value){++microphone_nonzero;break;}
                if(accept_capture&&fresh_packet)fresh_capture_ready=true;
                if(accept_capture)record_microphone_interval(vqe_output,in,320);
            }
            const bool fixture_frame=!probe_audio.finished()&&track->isOpen()&&
                Clock::now()-start>=std::chrono::milliseconds(500)&&probe_audio.next(in);
            auto encode_start=Clock::now();
            int size=opus_encode(encoder.get(),in,320,encoded,sizeof(encoded));
            record_opus_result(size);
            unsigned int encode_us=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-encode_start).count();
            max_encode_us=std::max(max_encode_us.load(),encode_us);
            if(size>0&&track->isOpen()){
                rtp_config->timestamp+=960;
                const bool accepted=track->send(reinterpret_cast<const rtc::byte *>(encoded),static_cast<size_t>(size));
                ++sent;
                if(accepted){
                    ++send_accepted;
                    time_first(first_uplink_ms);
                    if(first_speech_ms.load()==-1&&
                       std::any_of(std::begin(in),std::end(in),[](int16_t sample){return sample!=0;}))
                        time_first(first_speech_ms);
                    if(fixture_frame)++probe_pcm_sent;
                }else ++uplink_rejected;
            }
            if(options.probe&&options.probe_pcm.empty()&&!asked&&Clock::now()-start>std::chrono::milliseconds(500)&&dc->isOpen()){
                relay_text(options.synthetic_text);asked=true;
            }
            short samples[960*2]{};
#ifdef ALISA_USE_NETEQ
            auto render_start=Clock::now();int rendered=0;
            {
                std::lock_guard<std::mutex> lock(mutex);
                for(int half=0;half<2;++half)if(alisa_neteq_render(neteq.get(),samples+half*960)==480)rendered+=480;
                AlisaNetEqStats n{};alisa_neteq_stats(neteq.get(),&n);reserve_ms=n.current_delay_ms;
            }
            if(rendered<960){if(!starving)++starvation_events;++starvation_blocks;starving=true;}
            else {starving=false;++decoded;}
            max_render_us=std::max(max_render_us.load(),static_cast<unsigned int>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-render_start).count()));
#else
            auto render_start=Clock::now();int queued_ms;bool source_idle;
            {
                std::lock_guard<std::mutex> lock(mutex);
                queued_ms=playout.buffered_ms();source_idle=playout.idle(std::chrono::duration_cast<std::chrono::microseconds>(render_start.time_since_epoch()).count());
            }
            reserve_ms=queued_ms+tempo.available()/48;
#ifdef ALISA_TRANSPORT_STUDY
            int speed=options.normal_speed?1000:static_cast<int>(tempo.update(reserve_ms.load())*1000);
#else
            int speed=static_cast<int>(tempo.update(reserve_ms.load())*1000);
#endif
            tempo_permille=speed;minimum_tempo_permille=std::min(minimum_tempo_permille.load(),speed);
            if(speed<999)++tempo_blocks;
            for(int batch=0;batch<6&&tempo.available()<960;++batch){
                std::optional<RtpPlayout::Frame> frame;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    frame=playout.pop(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count());
                }
                if(!frame)break;
                if(frame->reset){opus_decoder_ctl(decoder.get(),OPUS_RESET_STATE);tempo.clear();}
                auto &compressed=frame->bytes;
                short decoded_pcm[5760*2];
                int count=opus_decode(decoder.get(),compressed.empty()?nullptr:compressed.data(),static_cast<int>(compressed.size()),decoded_pcm,compressed.empty()?960:5760,0);
                if(count>0){
                    {std::lock_guard<std::mutex> lock(mutex);++sample_sizes[count];}
                    tempo.write(decoded_pcm,count);tail_flushed=false;++decoded;
                }
            }
            if(source_idle&&!tail_flushed){tempo.flush();tail_flushed=true;}
            // Do not consume a partial block and pad its end inside a word.
            int rendered=(tempo.available()>=960||source_idle)?tempo.read(samples,960):0;
            if(rendered<960&&decoded>0&&!source_idle){
                if(!starving)++starvation_events;
                ++starvation_blocks;starving=true;
                if(last_speech!=Clock::time_point::min()&&Clock::now()-last_speech<std::chrono::milliseconds(200))++speech_gap_blocks;
            }else starving=false;
            max_render_us=std::max(max_render_us.load(),static_cast<unsigned int>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-render_start).count()));
#endif
            bool sound=false;
            for(short value:samples)sound|=value!=0;
            if(sound)++nonzero;
            int peak=0;long long power=0;
            for(short value:samples){peak=std::max(peak,std::abs(int(value)));power+=int(value)*int(value);}
            if(power>1920LL*128*128){
                last_speech=Clock::now();++audible_blocks;
                if(!options.probe_pcm.empty()&&first_speech_ms.load()>=0)++probe_answer_blocks;
            }
            is_speaking=last_speech!=Clock::time_point::min()&&Clock::now()-last_speech<std::chrono::milliseconds(250);
            silence=peak?0:silence+1;if(silence>=6)gain=1.995262f;
            float wanted=peak?std::min(1.995262f,31128.0f/peak):1.995262f;
            gain=wanted<gain?wanted:gain+(wanted-gain)*0.08f;
            for(auto &value:samples)value=static_cast<short>(std::clamp(int(value*gain),-31128,31128));
            maybe_start_ready_sound();
            if(ready_sound_started&&!ready_sound_finished&&!ready_sound_cancelled){
                const auto context=readiness_snapshot();
                const bool current=!options.session_current||options.session_current();
                if(!context.gate.dialog_focus||!current||failed||stop_requested||stopping){
                    ready_sound.cancel();ready_sound_cancelled=true;ready_sound_end_mono_ns=monotonic_ns();
                    record_ready_event("ready_sound_cancelled",context,!current?"superseded":
                        !context.gate.dialog_focus?"focus_lost":"session_closed");
                }else if(ready_sound.playing()){
                    const size_t mixed=ready_sound.mix(samples,960,ready_sound_volume);
                    if(mixed==0){
                        ready_sound.cancel();ready_sound_cancelled=true;ready_sound_end_mono_ns=monotonic_ns();
                        record_ready_event("ready_sound_error",context,"playback_state_invalid");
                        record_ready_event("ready_sound_cancelled",context,"playback_state_invalid");
                    }else if(!ready_sound.playing())ready_sound_end_pending=true;
                }
            }
            auto write_start=Clock::now();output.write(samples,960);
            alsa_underruns=output.underruns;
            if(ready_sound_end_pending){
                ready_sound_end_pending=false;ready_sound_finished=true;
                auto ended=Clock::now();ready_sound_end_mono_ns=monotonic_ns(ended);sound_duration_ms=elapsed_ms(sound_started_at,ended);
                record_ready_event("ready_sound_end",readiness_snapshot());
            }
            unsigned int write_us=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-write_start).count();
            max_write_us=std::max(max_write_us.load(),write_us);
            if(options.probe){
                // Wait beyond the complete reply so the server can persist the
                // final parent, rather than closing on the first audio chunk.
                const auto answer_blocks=options.probe_pcm.empty()?audible_blocks.load():probe_answer_blocks.load();
                if(probe_audio.finished()&&answer_blocks>8&&assistant_seen&&Clock::now()-start>std::chrono::seconds(5)&&
                   last_speech!=Clock::time_point::min()&&Clock::now()-last_speech>std::chrono::seconds(2))break;
                if(Clock::now()-start>std::chrono::seconds(30))break;
            }
            tick+=std::chrono::milliseconds(20);std::this_thread::sleep_until(tick);
        }
        finish_ready_sound("session_closed");
        if(session_end_mono_ns<0){
            if(failed)set_session_end("runtime_or_server_failure","native_runtime");
            else if(stop_requested)set_session_end("stop_requested","native_runtime");
            else if(stopping)set_session_end("process_stopping","process_shutdown");
            else set_session_end("audio_loop_ended","native_runtime");
        }
        json result=stats();result["underruns"]=output.underruns;
        const bool input_sent=options.probe_pcm.empty()||(probe_audio.finished()&&
            probe_pcm_sent==(options.probe_pcm.size()+319)/320&&first_speech_ms>=0);
        const auto answer_blocks=options.probe_pcm.empty()?audible_blocks.load():probe_answer_blocks.load();
        result["success"]=!failed&&input_sent&&answer_blocks>8&&assistant_seen;
        {std::lock_guard<std::mutex> lock(mutex);result["identity"]=identity;
            if(!server_state.error.empty())result["error"]=server_state.error;
            else if(!input_sent&&!failed&&!stop_requested&&!stopping)result["error"]="probe_pcm_incomplete";
            if(options.probe&&options.probe_pcm.empty())result["synthetic_caption"]=probe_caption;}
        stop();pc->close();resource_diagnostics->event("peer_connection_close_called");return result;
    }
    ~VoiceCall(){
        finish_ready_sound("session_abandoned");stop();
        if(pc){pc->close();resource_diagnostics->event("peer_connection_close_called_in_destructor");}
    }
};
