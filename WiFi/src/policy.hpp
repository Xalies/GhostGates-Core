#pragma once
#include "client.hpp"
#include "settings.hpp"
#include <chrono>
#include <algorithm>
#include <utility>

namespace wifi {
// On demand, the picker can configure the radio but cannot bring a connection
// up. Only the presence of a local application request permits association.
template<class Driver,class Clock=std::chrono::steady_clock>
class Policy {
    using Time=typename Clock::time_point;
    Driver& radio;
    const std::string path;
    Settings prefs{};
    Profile pending{};
    bool manual=false, waitingForScan=false, usingSaved=false;
    bool visible=false, requested=false, retryInMenu=false;
    Time nextAttempt{};
    std::string notice;

    void clear_pending() {
        std::fill(pending.psk.begin(),pending.psk.end(),'\0');
        pending={};
    }
    bool save(const Profile& p) {
        Settings replacement{prefs.automatic,p};
        if(!save_settings(path,replacement)) return false;
        prefs=std::move(replacement);
        return true;
    }
    void release() {
        usingSaved=manual=waitingForScan=false;
        clear_pending();
        if(visible) radio.disconnect();
        else radio.stop();
    }
    bool can_join_saved() const {
        const auto& list=radio.snapshot().networks;
        return configured() && std::any_of(list.begin(),list.end(),[&](const Network& n){
            return n.security==Security::Wpa2 && n.ssid==prefs.saved.ssid;
        });
    }
    void attempt(Time now) {
        // Wait for a current scan. Never use the strongest or first SSID as a fallback.
        if(!waitingForScan) {
            notice.clear(); // Show association and DHCP errors after an offline Save.
            if(!radio.snapshot().scanning) radio.scan();
            waitingForScan=true;
        }
        if(radio.snapshot().scanning) return;
        waitingForScan=retryInMenu=false;
        nextAttempt=now+std::chrono::seconds(30);
        if(can_join_saved() && radio.join(prefs.saved)) usingSaved=true;
        else if(!visible) radio.stop();
    }
public:
    Policy(Driver& d,std::string file):radio(d),path(std::move(file)) {
        load_settings(path,prefs);
    }
    bool configured() const {return !prefs.saved.ssid.empty();}
    bool connected() const {return radio.snapshot().connected;}
    void menu(bool open) {
        visible=open;
        if(!open) {
            retryInMenu=false;
            if(!manual && !usingSaved && !waitingForScan) radio.stop();
        }
    }
    State state() const {
        State s=radio.snapshot();
        s.automatic=prefs.automatic;
        s.saved=prefs.saved.ssid;
        if(!notice.empty()) s.status=notice;
        return s;
    }
    bool automatic(bool enabled) {
        if(enabled==prefs.automatic) return true;
        Settings change{enabled,prefs.saved};
        if(!save_settings(path,change)) return false;
        prefs.automatic=enabled;
        notice.clear();
        if(!enabled && !requested) release();
        if(enabled) {
            retryInMenu=true;
            nextAttempt={};
            if(connected() && radio.snapshot().current==prefs.saved.ssid) {
                manual=false;
                usingSaved=true;
            }
        }
        return true;
    }
    bool forget() {
        Settings change{prefs.automatic,{}};
        if(!save_settings(path,change)) return false;
        if(usingSaved || (configured() && radio.snapshot().current==prefs.saved.ssid)) release();
        prefs=std::move(change);
        waitingForScan=retryInMenu=false;
        notice.clear();
        return true;
    }
    bool scan() {
        notice.clear();
        if(radio.snapshot().busy || radio.snapshot().scanning) return true;
        return radio.scan();
    }
    bool join(const std::string& name,const std::string& pass) {
        Profile choice;
        if(!make_profile(name,pass,choice)) return false;
        if(!prefs.automatic) {
            const auto& list=radio.snapshot().networks;
            if(choice.psk.empty() || !std::any_of(list.begin(),list.end(),[&](const Network& n) {
                return n.ssid==name && n.security==Security::Wpa2;
            }) || !save(choice)) return false;
            // Do not interrupt an app that is already transferring data.
            notice=radio.active() && requested ?
                "Saved for the next connection." : "Network saved.";
            if(!requested && radio.active()) release();
            nextAttempt={};
            return true;
        }
        if(!radio.join(choice)) return false;
        pending=std::move(choice);
        manual=true;
        usingSaved=waitingForScan=retryInMenu=false;
        notice.clear();
        return true;
    }
    bool connect() {
        if(!prefs.automatic || !can_join_saved()) return false;
        if(connected() && radio.snapshot().current==prefs.saved.ssid) return true;
        if(!radio.join(prefs.saved)) return false;
        clear_pending();
        manual=true;
        usingSaved=waitingForScan=retryInMenu=false;
        notice.clear();
        return true;
    }
    void tick(bool demand) {
        auto now=Clock::now();
        if(demand && !requested) nextAttempt={};
        requested=demand;
        if(!prefs.automatic && !demand) {
            if(radio.active() || waitingForScan || manual || usingSaved) release();
            // The only activity allowed without a request is a picker scan.
            if(visible) radio.tick();
            return;
        }
        radio.tick();
        const State& s=radio.snapshot();
        if(!pending.ssid.empty() && s.connected && s.current==pending.ssid) {
            if(!pending.psk.empty()) {
                if(!save(pending)) notice="Connected. Could not remember this network.";
                else if(prefs.automatic) {
                    manual=false;
                    usingSaved=true;
                }
            }
            clear_pending();
        }
        if((manual || usingSaved) && !s.connected && !s.busy) {
            clear_pending();
            manual=usingSaved=false;
            nextAttempt=now+std::chrono::seconds(30);
            if(!visible) radio.stop();
        }
        if(manual) return;
        if(!configured()) {
            if(usingSaved || waitingForScan) release();
            return;
        }
        if(usingSaved || s.connected || s.busy || now<nextAttempt) return;
        if(visible && !retryInMenu && !waitingForScan && !demand) return;
        attempt(now);
    }
};
} // namespace wifi
