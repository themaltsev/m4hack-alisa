#pragma once

#include "effects.hpp"
#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace m4x {

// Every readiness input is an observed state, never a timer or inferred delay.
struct ReadyGate {
    bool authenticated=false;
    bool dialog_focus=false;
    bool ice_completed=false;
    bool peer_connected=false;
    bool data_channel_open=false;
    bool server_session_initialized=false;
    bool microphone_bound=false;
    bool microphone_capture_active=false;
    bool opus_uplink_started=false;
    bool server_listening=false;

    bool ready()const{
        return authenticated&&dialog_focus&&ice_completed&&peer_connected&&
            data_channel_open&&server_session_initialized&&microphone_bound&&
            microphone_capture_active&&opus_uplink_started&&server_listening;
    }
};

class ReadyOnce {
    bool emitted=false;
public:
    bool observe(const ReadyGate &gate){
        if(emitted||!gate.ready())return false;
        emitted=true;return true;
    }
    bool has_emitted()const{return emitted;}
};

class ReadySoundEngine {
    std::vector<int16_t> pcm;
    size_t cursor_frames=0;
    bool active=false;

    static uint16_t u16(const std::vector<unsigned char> &b,size_t p){
        return static_cast<uint16_t>(b[p]|(uint16_t(b[p+1])<<8));
    }
    static uint32_t u32(const std::vector<unsigned char> &b,size_t p){
        return uint32_t(b[p])|(uint32_t(b[p+1])<<8)|(uint32_t(b[p+2])<<16)|(uint32_t(b[p+3])<<24);
    }
    static bool fourcc(const std::vector<unsigned char> &b,size_t p,const char *s){
        return p+4<=b.size()&&std::equal(s,s+4,b.begin()+static_cast<std::ptrdiff_t>(p));
    }
    void set_pcm(std::vector<int16_t> data){pcm=std::move(data);cursor_frames=0;active=!pcm.empty();}

public:
    static constexpr unsigned int output_rate=48000;

    bool load_pcm_wav(const std::filesystem::path &path,std::string &error){
        error.clear();
        std::error_code ec;
        const auto size=std::filesystem::file_size(path,ec);
        if(ec){error="file_missing";return false;}
        if(size<44||size>2*1024*1024){error="invalid_wav";return false;}
        std::ifstream in(path,std::ios::binary);
        if(!in){error="file_unreadable";return false;}
        std::vector<unsigned char> bytes(static_cast<size_t>(size));
        in.read(reinterpret_cast<char *>(bytes.data()),static_cast<std::streamsize>(bytes.size()));
        if(!in||!fourcc(bytes,0,"RIFF")||!fourcc(bytes,8,"WAVE")){error="invalid_wav";return false;}

        uint16_t format=0,channels=0,bits=0,block_align=0;
        uint32_t rate=0,data_offset=0,data_size=0;
        for(size_t p=12;p+8<=bytes.size();){
            const uint32_t chunk_size=u32(bytes,p+4);
            const size_t content=p+8;
            if(chunk_size>bytes.size()-content){error="invalid_wav";return false;}
            if(fourcc(bytes,p,"fmt ")){
                if(chunk_size<16){error="invalid_wav";return false;}
                format=u16(bytes,content);channels=u16(bytes,content+2);rate=u32(bytes,content+4);
                block_align=u16(bytes,content+12);bits=u16(bytes,content+14);
            }else if(fourcc(bytes,p,"data")){
                data_offset=static_cast<uint32_t>(content);data_size=chunk_size;
            }
            const size_t next=content+chunk_size+(chunk_size&1u);
            if(next<=p||next>bytes.size())break;
            p=next;
        }
        if(format!=1||bits!=16||(channels!=1&&channels!=2)||rate<8000||rate>output_rate||
           block_align!=channels*2||!data_size||data_size%block_align||
           data_offset>bytes.size()||data_size>bytes.size()-data_offset){error="invalid_wav";return false;}

        const size_t source_frames=data_size/block_align;
        const size_t output_frames=(source_frames*output_rate+rate-1)/rate;
        if(!source_frames||output_frames>output_rate*10u){error="invalid_wav";return false;}
        std::vector<int16_t> converted(output_frames*2);
        for(size_t out=0;out<output_frames;++out){
            const uint64_t position=static_cast<uint64_t>(out)*rate;
            const size_t left=static_cast<size_t>(position/output_rate);
            const size_t right=std::min(left+1,source_frames-1);
            const unsigned int fraction=static_cast<unsigned int>(position%output_rate);
            auto sample=[&](size_t frame,unsigned int channel){
                const size_t source_channel=channels==1?0:channel;
                const size_t p=data_offset+(frame*channels+source_channel)*2;
                return static_cast<int16_t>(u16(bytes,p));
            };
            for(unsigned int channel=0;channel<2;++channel){
                const int64_t a=sample(left,channel),b=sample(right,channel);
                converted[out*2+channel]=static_cast<int16_t>(a+(b-a)*fraction/output_rate);
            }
        }
        set_pcm(std::move(converted));
        return true;
    }

    void load_original_cue(){
        std::vector<int16_t> original(10u*960u*2u);
        for(int block=0;block<10;++block)mode_cue_block(true,block,original.data()+block*960u*2u);
        set_pcm(std::move(original));
    }

    void start(){cursor_frames=0;active=!pcm.empty();}
    void cancel(){active=false;cursor_frames=0;}
    bool playing()const{return active;}
    bool finished()const{return !active;}
    size_t total_frames()const{return pcm.size()/2;}
    size_t position_frames()const{return cursor_frames;}

    // Called only by the existing playback loop after mic capture/Opus send.
    // No locks, ALSA operations, or waits occur here.
    size_t mix(int16_t *output,size_t frames,unsigned int volume_percent){
        if(!active||!output||volume_percent==0)return 0;
        volume_percent=std::min(volume_percent,100u);
        const size_t count=std::min(frames,total_frames()-cursor_frames);
        for(size_t i=0;i<count*2;++i){
            const int mixed=output[i]+int(pcm[cursor_frames*2+i])*static_cast<int>(volume_percent)/100;
            output[i]=static_cast<int16_t>(std::clamp(mixed,-32768,32767));
        }
        cursor_frames+=count;
        if(cursor_frames>=total_frames())active=false;
        return count;
    }
};

} // namespace m4x
