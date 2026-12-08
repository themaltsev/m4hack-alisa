#pragma once

#include "common.hpp"
#include <rtc/rtc.hpp>
#include <algorithm>
#include <array>
#include <limits>

// Bounded numeric-only observations. This handler sits after packetization;
// the base RTCP receiver remains responsible for its original behavior.
class M4TransportDiagnostics {
    mutable std::mutex mutex;
    const rtc::SSRC expected_ssrc;
    uint64_t rtp_packets=0,rtp_wire_bytes=0,rtp_payload_bytes=0;
    uint64_t rtp_sequence_gaps=0,rtp_timestamp_step_anomalies=0,rtp_ssrc_mismatches=0,rtp_malformed=0;
    uint16_t first_sequence=0,last_sequence=0;
    uint32_t first_timestamp=0,last_timestamp=0,first_ssrc=0,last_ssrc=0;
    uint64_t min_wire_bytes=std::numeric_limits<uint64_t>::max(),max_wire_bytes=0;
    bool have_rtp=false;
    uint64_t receiver_reports=0,matching_report_blocks=0,malformed_rtcp=0;
    std::vector<json> rr_samples;
public:
    explicit M4TransportDiagnostics(rtc::SSRC ssrc):expected_ssrc(ssrc){rr_samples.reserve(8);}

    void outgoing_rtp(const rtc::message_vector &messages){
        std::lock_guard<std::mutex> lock(mutex);
        for(const auto &message:messages){
            if(!message||message->type!=rtc::Message::Binary)continue;
            if(message->size()<sizeof(rtc::RtpHeader)){++rtp_malformed;continue;}
            const auto *header=reinterpret_cast<const rtc::RtpHeader *>(message->data());
            if(header->version()!=2){++rtp_malformed;continue;}
            const auto sequence=header->seqNumber();
            const auto timestamp=header->timestamp();
            const auto ssrc=header->ssrc();
            const size_t header_size=header->getSize();
            if(header_size>message->size()){++rtp_malformed;continue;}
            if(have_rtp){
                if(sequence!=static_cast<uint16_t>(last_sequence+1))++rtp_sequence_gaps;
                if(static_cast<uint32_t>(timestamp-last_timestamp)!=960)++rtp_timestamp_step_anomalies;
            }else{
                first_sequence=sequence;first_timestamp=timestamp;first_ssrc=ssrc;have_rtp=true;
            }
            if(ssrc!=expected_ssrc)++rtp_ssrc_mismatches;
            last_sequence=sequence;last_timestamp=timestamp;last_ssrc=ssrc;
            ++rtp_packets;rtp_wire_bytes+=message->size();
            rtp_payload_bytes+=message->size()-header_size;
            min_wire_bytes=std::min<uint64_t>(min_wire_bytes,message->size());
            max_wire_bytes=std::max<uint64_t>(max_wire_bytes,message->size());
        }
    }

    void incoming_rtcp(const rtc::message_vector &messages){
        std::lock_guard<std::mutex> lock(mutex);
        for(const auto &message:messages){
            if(!message||message->type!=rtc::Message::Control)continue;
            size_t offset=0;
            while(offset+sizeof(rtc::RtcpHeader)<=message->size()){
                const auto *header=reinterpret_cast<const rtc::RtcpHeader *>(message->data()+offset);
                const size_t bytes=header->lengthInBytes();
                if(header->version()!=2||bytes<sizeof(rtc::RtcpHeader)||bytes>message->size()-offset){++malformed_rtcp;break;}
                if(header->payloadType()==201){
                    ++receiver_reports;
                    const auto count=header->reportCount();
                    if(bytes<rtc::RtcpRr::SizeWithReportBlocks(count)){++malformed_rtcp;offset+=bytes;continue;}
                    const auto *rr=reinterpret_cast<const rtc::RtcpRr *>(message->data()+offset);
                    for(unsigned int i=0;i<count;++i){
                        const auto *block=rr->getReportBlock(static_cast<int>(i));
                        if(!block||block->getSSRC()!=expected_ssrc)continue;
                        ++matching_report_blocks;
                        json sample={{"sender_ssrc",rr->senderSSRC()},
                            {"fraction_lost",block->getFractionLost()},
                            {"packets_lost_cumulative",block->getPacketsLostCount()},
                            {"highest_sequence",block->extendedHighestSeqNo()},
                            {"jitter_rtp_ticks",block->jitter()},
                            {"lsr_ntp_middle",block->getNTPOfSR()},
                            {"dlsr_ticks",block->delaySinceSR()}};
                        if(rr_samples.size()==8)rr_samples.erase(rr_samples.begin());
                        rr_samples.push_back(std::move(sample));
                    }
                }
                offset+=bytes;
            }
        }
    }

    json stats()const{
        std::lock_guard<std::mutex> lock(mutex);
        return {{"standard_webrtc_getStats","unavailable_libdatachannel_0.24.6_has_no_RTPStatsReport"},
            {"outbound_rtp",{{"source","post_packetizer_media_handler"},{"packet_count",rtp_packets},
                {"wire_bytes",rtp_wire_bytes},{"payload_bytes",rtp_payload_bytes},
                {"wire_packet_bytes_min",have_rtp?json(min_wire_bytes):json(nullptr)},
                {"wire_packet_bytes_max",have_rtp?json(max_wire_bytes):json(nullptr)},
                {"expected_ssrc",expected_ssrc},{"first_ssrc",have_rtp?json(first_ssrc):json(nullptr)},
                {"last_ssrc",have_rtp?json(last_ssrc):json(nullptr)},
                {"first_sequence",have_rtp?json(first_sequence):json(nullptr)},
                {"last_sequence",have_rtp?json(last_sequence):json(nullptr)},
                {"sequence_gaps",rtp_sequence_gaps},
                {"first_timestamp",have_rtp?json(first_timestamp):json(nullptr)},
                {"last_timestamp",have_rtp?json(last_timestamp):json(nullptr)},
                {"timestamp_step_anomalies_expected_960",rtp_timestamp_step_anomalies},
                {"ssrc_mismatches",rtp_ssrc_mismatches},{"malformed_packets",rtp_malformed}}},
            {"remote_inbound_rtp",{{"standard_stats","unavailable"},
                {"rtcp_receiver_reports_available",true},{"receiver_report_count",receiver_reports},
                {"matching_report_blocks",matching_report_blocks},{"malformed_rtcp_packets",malformed_rtcp},
                {"recent_matching_report_blocks",rr_samples}}},
            {"outgoing_rtcp_sender_reports",{{"available",false},
                {"reason","libdatachannel_0.24.6_RtcpSrReporter_is_final_and_emits_SR_via_private_send_callback"}}}};
    }
};

class M4AuditedRtcpReceivingSession final:public rtc::RtcpReceivingSession {
    std::shared_ptr<M4TransportDiagnostics> diagnostics;
public:
    explicit M4AuditedRtcpReceivingSession(std::shared_ptr<M4TransportDiagnostics> audit)
        :diagnostics(std::move(audit)){}
    void outgoing(rtc::message_vector &messages,const rtc::message_callback &send)override{
        (void)send;
        diagnostics->outgoing_rtp(messages);
    }
    void incoming(rtc::message_vector &messages,const rtc::message_callback &send)override{
        diagnostics->incoming_rtcp(messages);
        rtc::RtcpReceivingSession::incoming(messages,send);
    }
};
