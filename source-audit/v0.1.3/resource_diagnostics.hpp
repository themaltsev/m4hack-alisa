#pragma once

#include "common.hpp"
#include <dirent.h>
#include <vector>

// Small, bounded per-call lifecycle trace; no audio, signalling or user text.
class CallResourceDiagnostics {
    mutable std::mutex mutex;
    std::vector<json> events;
    std::vector<json> snapshots;
    static int64_t now_ns(){
        return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
    }
    static unsigned int directory_entries(const char *path){
        DIR *dir=opendir(path);if(!dir)return 0;
        unsigned int count=0;
        while(auto *entry=readdir(dir))if(entry->d_name[0]!='.')++count;
        closedir(dir);return count;
    }
public:
    CallResourceDiagnostics(){events.reserve(48);snapshots.reserve(4);}
    void event(const char *name){
        std::lock_guard<std::mutex> lock(mutex);
        if(events.size()<48)events.push_back({{"event",name},{"monotonic_ns",now_ns()}});
    }
    void snapshot(const char *label){
        json row={{"label",label},{"monotonic_ns",now_ns()},
            {"process_fd_entries_including_probe_fd",directory_entries("/proc/self/fd")},
            {"process_thread_count",directory_entries("/proc/self/task")},
            {"process_rss_kib",rss_kib()}};
        std::lock_guard<std::mutex> lock(mutex);
        if(snapshots.size()<4)snapshots.push_back(std::move(row));
    }
    json value()const{
        std::lock_guard<std::mutex> lock(mutex);
        return {{"events",events},{"process_snapshots",snapshots}};
    }
};
