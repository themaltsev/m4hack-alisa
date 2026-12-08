#pragma once
#include "voice_call.hpp"
#include "settings.hpp"
#include "children.hpp"
#include "http_server.hpp"
#include <cmath>

inline std::string safe_error(const std::exception &exc){
    std::string value=exc.what();
    if(value.size()>80||value.find_first_not_of("abcdefghijklmnopqrstuvwxyz_0123456789")!=std::string::npos)return "native_client_failed";
    return value;
}

class VoiceDaemon {
    fs::path state,base;Settings settings;bool test_mode;
    std::unique_ptr<StationAgent> agent;
    std::shared_ptr<VoiceCall> call;
    std::shared_ptr<Child> indicator;
    std::mutex mutex;std::condition_variable changed;
    std::deque<json> requests;std::thread worker,heartbeat;
    std::atomic<bool> ending{false};std::string phase="idle",error;
    std::string led_style=indicator_environment_style();
    std::atomic<bool> preparing_cancel{false};unsigned long generation=0;
    json last_stats=json::object();unsigned int calls=0;
    bool opened_by_voice=false;
    Clock::time_point previous_session_end{};bool has_previous_session_end=false;
    json lifecycle_events=json::array();uint64_t current_call_number=0;
    std::string current_call_id,current_session_id;
    static int64_t diagnostic_mono_ns(){return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();}
    static int64_t diagnostic_wall_ms(){return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();}
    void transition_phase_locked(const std::string &next,const std::string &reason,const std::string &initiator){
        if(phase==next)return;
        json event={{"from",phase},{"to",next},{"reason",reason},{"initiator",initiator},
            {"call_number",current_call_number},{"monotonic_ns",diagnostic_mono_ns()},{"wall_time_unix_ms",diagnostic_wall_ms()}};
        if(call){event["call_id"]=call->diagnostic_call_id();event["session_id"]=call->diagnostic_session_id();}
        else if(!current_call_id.empty()){event["call_id"]=current_call_id;event["session_id"]=current_session_id;}
        if(lifecycle_events.size()<256)lifecycle_events.push_back(event);
        phase=next;
    }
    void close_cue(){
        if(test_mode||stopping||ending)return;
        try{
            PcmOutput pcm("default");
            for(int block=0;block<10;++block){
                short samples[960*2];
                mode_cue_block(false,block,samples);pcm.write(samples,960);
            }pcm.drain();
        }catch(const std::exception &){}
    }
    void run_calls(){
        while(!ending&&!stopping){
            json request;
            std::optional<Clock::time_point> prior_session_end;
            {
                std::unique_lock<std::mutex> lock(mutex);
                changed.wait_for(lock,std::chrono::seconds(1),[&]{return !requests.empty()||ending||stopping;});
                if(ending||stopping)break;if(requests.empty())continue;
                request=std::move(requests.front());requests.pop_front();
                if(has_previous_session_end)prior_session_end=previous_session_end;
                opened_by_voice=request.value("_voice_command",false);
                current_call_number=calls+1;current_call_id.clear();current_session_id.clear();
                transition_phase_locked("connecting","open_requested",opened_by_voice?"station_voice_command":"control_api");
                error.clear();last_stats=json::object();preparing_cancel=false;
            }
            std::string action=request.value("action",std::string());
            if(action=="close")continue;
            std::thread indicator_reader;
            std::shared_ptr<Child> light;
            std::shared_ptr<VoiceCall> active;
            std::shared_ptr<CallResourceDiagnostics> call_resources;
            try{
                if(agent&&!agent->acquire())throw std::runtime_error("native_focus_not_ready");
                auto still_current=[&]{std::lock_guard<std::mutex> lock(mutex);
                    return request.value("_generation",0UL)==generation&&!stopping&&!ending;};
                if(!still_current())throw std::runtime_error("call_cancelled");
                if(!test_mode){
                    light=std::make_shared<Child>();light->start({"sh",(base/"indicator.sh").string()},{});
                    int readfd=fcntl(light->output,F_DUPFD_CLOEXEC,3);
                    indicator_reader=std::thread([readfd]{char b[128];while(read(readfd,b,sizeof(b))>0){}close(readfd);});
                    std::lock_guard<std::mutex> lock(mutex);indicator=light;
                }
                auto entry=settings.select(action,request.value("chat_id",std::string()));
                auto auth=ensure_web_auth(state/"web-session.json",&preparing_cancel);
                if(!still_current())throw std::runtime_error("call_cancelled");
                std::string account=auth.contains("account_id")&&auth["account_id"].is_string()?auth["account_id"].get<std::string>():"";
                if(!entry.value("account_id",std::string()).empty()&&entry["account_id"]!=account)throw std::runtime_error("chat_account_mismatch");
                CallOptions options;
                options.authenticated=true;
                const int64_t opened_ns=request.contains("_opened_mono_ns")&&request["_opened_mono_ns"].is_number_integer()?
                    request["_opened_mono_ns"].get<int64_t>():std::chrono::duration_cast<std::chrono::nanoseconds>(
                        Clock::now().time_since_epoch()).count();
                options.command_opened_at=Clock::time_point(std::chrono::nanoseconds(opened_ns));
                options.previous_session_end=prior_session_end;
                options.sound_config=base/"sound-engine.json";options.sound_directory=base/"sounds";
                options.voice=settings.view().value("voice",std::string("cove"));
                options.device=test_mode?"null":"default";
                if(!test_mode)options.microphone=(runtime_directory/"microphone.sock").string();
                options.conversation_id=entry.value("conversation_id",std::string());
                options.parent_message_id=entry.value("parent_message_id",std::string());
                options.voice_session_id=entry.value("voice_session_id",std::string());
                auto call_generation=request.value("_generation",0UL);
                options.focus_ready=[this]{return agent&&agent->focus_ready();};
                options.session_current=[this,call_generation]{std::lock_guard<std::mutex> lock(mutex);
                    return call_generation==generation&&!stopping&&!ending;};
                options.connected=[this,call_generation]{std::lock_guard<std::mutex> lock(mutex);
                    if(call_generation==generation&&!stopping&&!ending)transition_phase_locked("active","transport_connected","native_runtime");};
                std::string id=entry["id"].get<std::string>();
                options.update=[this,id,account](const json &values){settings.update(id,values,account);};
                active=std::make_shared<VoiceCall>(options);
                call_resources=active->resource_lifecycle_handle();
                call_resources->event("daemon_call_object_ready");
                {std::lock_guard<std::mutex> lock(mutex);
                    if(request.value("_generation",0UL)!=generation)throw std::runtime_error("call_cancelled");
                    call=active;current_call_id=active->diagnostic_call_id();current_session_id=active->diagnostic_session_id();
                    transition_phase_locked("connecting","call_object_ready","native_runtime");error.clear();++calls;}
                json result=active->run(auth);
                {std::lock_guard<std::mutex> lock(mutex);last_stats=result;last_stats.erase("identity");
                    if(result.contains("error"))error=result["error"].get<std::string>();}
            }catch(const std::exception &exc){
                std::string reason=safe_error(exc);
                json diagnostic=json::object();
                if(active){active->finish(reason);active->stop(reason,"native_runtime");diagnostic=active->stats();
                    diagnostic["success"]=false;diagnostic["error"]=reason;}
                std::lock_guard<std::mutex> lock(mutex);
                last_stats=std::move(diagnostic);
                if(reason!="call_cancelled"&&reason!="https_transport_42")error=reason;
            }
            // Close an early-failed PeerConnection before returning the device
            // to Alice; no callbacks from this call should outlive cleanup.
            const bool had_call=static_cast<bool>(active);
            if(active)active->stop();
            if(had_call){
                std::lock_guard<std::mutex> lock(mutex);
                const auto end=last_stats.value("session_end",json::object());
                transition_phase_locked("stopping",end.value("reason",std::string("call_finished")),
                    end.value("initiator",std::string("native_runtime")));
            }
            {std::lock_guard<std::mutex> lock(mutex);call.reset();}
            active.reset();
            if(agent)agent->idle();
            if(had_call){std::lock_guard<std::mutex> lock(mutex);previous_session_end=Clock::now();has_previous_session_end=true;}
            bool cue=false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                const auto end=last_stats.value("session_end",json::object());
                transition_phase_locked("idle",end.value("reason",std::string("call_finished")),
                    end.value("initiator",std::string("native_runtime")));
                call.reset();indicator.reset();
                if(!last_stats.is_null()&&last_stats.is_object())last_stats["phase_transitions"]=lifecycle_events;
                cue=requests.empty();
            }
            if(light){light->send("0\n");light->finish();}
            if(indicator_reader.joinable())indicator_reader.join();
            if(call_resources){
                call_resources->event("daemon_call_references_released");
                call_resources->snapshot("after_call_resources_released");
                std::lock_guard<std::mutex> lock(mutex);
                if(last_stats.is_object())last_stats["resource_lifecycle"]=call_resources->value();
            }
            if(cue)close_cue();
        }
        if(agent)agent->idle();
    }
public:
    VoiceDaemon(fs::path directory,bool synthetic):state(std::move(directory)),base(state.parent_path()),settings(state/"settings.json"),test_mode(synthetic){
        if(!test_mode){
            fs::create_directories(runtime_directory);fs::permissions(runtime_directory,fs::perms::owner_all);
            fs::copy_file(base/"focus-0.wav",runtime_directory/"focus-0.wav",fs::copy_options::overwrite_existing);
            agent=std::make_unique<StationAgent>(base,[this](const json &event){
                auto name=event.value("event",std::string());
                if(name=="command")submit({{"action",event.value("action",std::string())}},true);
                if(name=="wake"){
                    std::shared_ptr<VoiceCall> active;{std::lock_guard<std::mutex> lock(mutex);active=call;}
                    if(active)active->interrupt();
                }
                if(name=="agent_exit"||name=="heartbeat_timeout"||name=="focus_error"){
                    std::lock_guard<std::mutex> lock(mutex);
                    if(call){call->stop("station_agent_unavailable",name);transition_phase_locked("stopping","station_agent_unavailable",name);}
                    error="station_agent_unavailable";preparing_cancel=true;ending=true;stopping=true;changed.notify_all();
                }
            });
        }
        worker=std::thread([this]{run_calls();});
        heartbeat=std::thread([this]{
            while(!ending&&!stopping){
                std::shared_ptr<VoiceCall> active;std::shared_ptr<Child> light;std::string style;
                {std::lock_guard<std::mutex> lock(mutex);active=call;light=indicator;style=led_style;}
                bool speaking=active&&active->speaking();
                if(agent)agent->output_active(speaking);
                if(light)light->send(indicator_frame(speaking,std::chrono::duration<double>(Clock::now().time_since_epoch()).count(),style));
                std::this_thread::sleep_for(std::chrono::milliseconds(125));
            }
        });
    }
    json status(){
        json info;std::shared_ptr<VoiceCall> active;
        {std::lock_guard<std::mutex> lock(mutex);info={{"phase",phase},{"error",error},{"calls",calls},{"last_call",last_stats},{"led_style",led_style},
            {"phase_transitions",lifecycle_events}};
            if(calls||phase!="idle"||!error.empty())info["open_source"]=opened_by_voice?"voice_command":"control";
            active=call;}
        if(active)info["audio"]=active->stats();
        info["rss_kib"]=rss_kib();info["pid"]=getpid();info["test_mode"]=test_mode;
        info["agent_connected"]=test_mode||(agent&&agent->connected());
        if(agent){
            std::lock_guard<std::mutex> lock(agent->metadata_mutex);info["native"]=json::object();
            for(const char *key:{"mode","focus_ready","native_state","commands","recognition_starts","wake_blocks","wire_format"})
                if(agent->metadata.contains(key))info["native"][key]=agent->metadata[key];
        }
        info["login_saved"]=fs::exists(state/"web-session.json");
        auto preferences=settings.view();
        for(auto &chat:preferences["chats"]){chat.erase("conversation_id");chat.erase("parent_message_id");chat.erase("voice_session_id");chat.erase("account_id");}
        info["settings"]=preferences;return info;
    }
    json submit(const json &request,bool voice_command=false){
        const std::string action=request.value("action",std::string());
        if(action=="check"){
            std::shared_ptr<VoiceCall> active;
            {std::lock_guard<std::mutex> lock(mutex);if(phase!="active"||!call)throw std::runtime_error("voice_not_connected");active=call;}
            active->check();return {{"ok",true},{"synthetic_input",true}};
        }
        if(action=="voice"){settings.voice(request.value("voice",std::string()));return {{"ok",true}};}
        if(action=="led"){
            auto style=request.value("style",std::string());
            if(!valid_indicator_style(style))throw std::runtime_error("invalid_led_style");
            std::lock_guard<std::mutex> lock(mutex);led_style=style;
            return {{"ok",true},{"led_style",led_style}};
        }
        if(action=="rename"){settings.rename(request.value("chat_id",std::string()),request.value("title",std::string()));return {{"ok",true}};}
        if(action!="open"&&action!="new"&&action!="close"&&action!="previous"&&action!="select")throw std::runtime_error("unknown_action");
        std::lock_guard<std::mutex> lock(mutex);
        if(action=="open"&&(phase=="connecting"||phase=="active"))return {{"ok",true},{"already_open",true}};
        if(action=="select"&&request.value("chat_id",std::string()).empty())throw std::runtime_error("missing_chat");
        if(call){
            const std::string source=voice_command?"station_voice_command":"control_api";
            const std::string reason=action=="close"?"user_close":"session_replaced";
            call->stop(reason,source);transition_phase_locked("stopping",reason,source);
        }
        preparing_cancel=true;++generation;
        requests.clear();
        if(action=="close"){
            if(agent)agent->idle();if(!call)transition_phase_locked("idle","user_close_without_active_call",voice_command?"station_voice_command":"control_api");
        }else {
            error.clear();json queued=request;queued["_generation"]=generation;queued["_voice_command"]=voice_command;
            queued["_opened_mono_ns"]=std::chrono::duration_cast<std::chrono::nanoseconds>(
                Clock::now().time_since_epoch()).count();
            requests.push_back(std::move(queued));
        }
        changed.notify_all();return {{"ok",true},{"queued",true}};
    }
    void serve(){
        ControlServer server(18080,state,[this]{return status();},[this](const json &request){return submit(request);});
        server.run();
    }
    ~VoiceDaemon(){
        ending=true;preparing_cancel=true;changed.notify_all();
        {std::lock_guard<std::mutex> lock(mutex);if(call){call->stop("process_shutdown","daemon_destructor");transition_phase_locked("stopping","process_shutdown","daemon_destructor");}}
        if(worker.joinable())worker.join();if(heartbeat.joinable())heartbeat.join();agent.reset();
    }
};
