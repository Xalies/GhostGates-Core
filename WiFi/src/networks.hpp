#pragma once
#include "client.hpp"
#include <algorithm>
#include <cstdlib>
#include <sstream>

namespace wifi {
// wpa_supplicant escapes bytes in SCAN_RESULTS. Keep the original bytes
// for the SSID in SET_NETWORK, including tabs, quotes and trailing spaces.
inline std::string decode_name(const std::string& in) {
    std::string text;
    auto hex=[](char c) -> int {
        if(c>='0' && c<='9') return c-'0';
        if(c>='a' && c<='f') return c-'a'+10;
        if(c>='A' && c<='F') return c-'A'+10;
        return -1;
    };
    for(size_t i=0;i<in.size();++i) {
        if(in[i]!='\\') {text+=in[i]; continue;}
        if(++i==in.size()) return {};
        switch(in[i]) {
            case '\\': case '"': text+=in[i]; break;
            case 'n': text+='\n'; break;
            case 'r': text+='\r'; break;
            case 't': text+='\t'; break;
            case 'e': text+=char(27); break;
            case 'x': {
                if(i+2>=in.size()) return {};
                int a=hex(in[i+1]), b=hex(in[i+2]);
                if(a<0 || b<0) return {};
                text+=char(16*a+b); i+=2; break;
            }
            default: return {};
        }
    }
    if(text.size()>32 || text.find_first_not_of('\0')==std::string::npos) return {};
    return text;
}
inline std::string hex_name(const std::string& name) {
    constexpr char digits[]="0123456789abcdef";
    std::string out;
    for(unsigned char c:name) {out+=digits[c>>4]; out+=digits[c&15];}
    return out;
}
inline std::vector<Network> parse_scan(const std::string& data) {
    std::istringstream lines(data);
    std::string line;
    std::vector<Network> v;
    while(std::getline(lines,line)) {
        std::istringstream fields(line);
        std::string bssid,freq,signal,flags,encoded;
        if(!std::getline(fields,bssid,'\t') || bssid.size()!=17 ||
           !std::getline(fields,freq,'\t') || !std::getline(fields,signal,'\t') ||
           !std::getline(fields,flags,'\t') || !std::getline(fields,encoded)) continue;
        auto name=decode_name(encoded);
        if(name.empty() || flags.find("[ESS]")==std::string::npos) continue;
        Security sec=Security::Unsupported;
        if(flags=="[ESS]" || flags=="[WPS][ESS]") sec=Security::Open;
        if(flags.find("[WPA2-PSK")!=std::string::npos || flags.find("[RSN-PSK")!=std::string::npos)
            sec=Security::Wpa2;
        int power=std::clamp(atoi(signal.c_str()),-127,0);
        auto old=std::find_if(v.begin(),v.end(),[&](auto& n){return n.ssid==name;});
        if(old==v.end()) v.push_back({name,power,sec});
        else if(old->security==sec) old->dbm=std::max(old->dbm,power);
        else if(sec==Security::Wpa2 || (sec==Security::Unsupported && old->security==Security::Open))
            *old={name,power,sec}; // Never prefer an open duplicate over a protected network.
    }
    std::stable_sort(v.begin(),v.end(),[](auto& a,auto& b){return a.dbm>b.dbm;});
    return v;
}
} // namespace wifi
