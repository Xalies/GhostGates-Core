#pragma once
#include "menu.hpp"
#include "update_task.hpp"

namespace wifi::update {

template<class Runner=Task<>>
class Updates : private MenuStyle {
    enum class Page { Busy, Ready, Current, Available, Confirm, Installed, Restored, Failed };
    Runner& job;
    Page page=Page::Busy,origin=Page::Ready;
    std::string current,available,previous,message;
    bool restore=false;
    int row=0;

    void begin(Action a) {
        row=0;
        page=Page::Busy;
        job.start(a);
    }
    void fail(const std::string& reason) {
        message=reason;
        page=Page::Failed;
        row=0;
    }
    void refresh() {
        if(job.busy()) return;
        if(!job.finished()) {begin(Action::Status);return;}
        const auto& r=job.reply();
        if(!r.success()) {
            if(applying(job.operation())) { current.clear(); previous.clear(); }
            fail(r.error);
            return;
        }
        switch(job.operation()) {
        case Action::Status:
        case Action::Install:
        case Action::Rollback:
            current=r.current;
            previous=r.other=="0.0.0"?"":r.other;
            available.clear();
            page=job.operation()==Action::Status?Page::Ready:
                 job.operation()==Action::Install?Page::Installed:Page::Restored;
            break;
        case Action::Check:
            if(r.current!=current) {begin(Action::Status);return;}
            available=r.newer?r.other:"";
            page=r.newer?Page::Available:Page::Current;
            break;
        case Action::Download:
            if(!r.newer || r.current!=current || r.other!=available)
                fail("The release changed. Check for updates again.");
            else begin(Action::Install);
            break;
        }
    }
    void select() {
        if(page==Page::Confirm) {
            if(row==0) {page=origin;row=0;return;}
            begin(restore?Action::Rollback:Action::Download);
        } else if(row==1 || page==Page::Available) {
            restore=row==1;
            origin=page;
            row=0; // Cancel is always selected on entry.
            page=Page::Confirm;
        } else {
            available.clear();
            begin(current.empty()?Action::Status:Action::Check);
        }
    }
    static void option(Surface& s,int index,const std::string& text,bool focused) {
        const int y=648+index*99;
        if(focused) focusBox(s,left,y,right-left,86);
        s.text(left+28,y+18,body,white,text);
        if(focused) arrow(s,right-34,y+43,yellow);
    }
    static void footer(Surface& s,const std::string& text) {
        if(text.empty()) return;
        s.rect(left,867,right-left,2,line);
        fit(s,left+15,902,small,muted,text,right-left-30);
    }
    const char *progress() const {
        if(job.connecting()) return "Connecting to Wi-Fi...";
        switch(job.operation()) {
        case Action::Status: return "Reading installed version...";
        case Action::Check: return "Checking for updates...";
        case Action::Download: return "Downloading update...";
        case Action::Install: return "Installing update...";
        case Action::Rollback: return "Restoring previous version...";
        }
        return "";
    }
    void draw(Surface& s) const {
        bool confirm=page==Page::Confirm;
        heading(s,confirm?(restore?"Restore Version?":"Install Update?"):"Software Updates");
        s.text(left+23,288,bold,white,"GhostGates Core");
        if(!current.empty()) end(s,right-23,288,body,muted,"Installed   "+current);
        s.rect(left,375,right-left,2,line);
        int x=left+23;
        if(page==Page::Busy) {
            s.text(x,431,body,white,progress());
            int span=right-left-46,bar=span/5;
            auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now().time_since_epoch()).count();
            int pos=std::abs(int(ms%3000)-1500)*(span-bar)/1500;
            s.rounded(x,533,span,6,3,line);
            s.rounded(x+pos,533,bar,6,3,yellow);
            if(applying(job.operation())) footer(s,"Keep the goggles powered on.");
            else if(online(job.operation())) footer(s,"Press Back to cancel.");
            return;
        }
        if(confirm) {
            s.text(x,427,body,white,(restore?"Restore version ":"Install version ")+(restore?previous:available)+"?");
            s.text(x,501,small,muted,"Keep the goggles powered on until the update finishes.");
            option(s,0,"Cancel",row==0);
            option(s,1,restore?"Restore":"Download and Install",row==1);
            return;
        }
        if(page==Page::Failed) {
            s.text(x,412,body,white,"Update unavailable");
            fit(s,x,484,small,muted,message,right-left-46);
        } else if(page==Page::Available) {
            s.text(x,421,body,white,"Update available");
            end(s,right-23,421,body,yellow,available);
        } else if(page==Page::Current) {
            s.text(x,421,body,white,"GhostGates Core is up to date.");
        } else if(page==Page::Installed || page==Page::Restored) {
            s.text(x,421,body,white,page==Page::Installed?"Update installed.":"Previous version restored.");
            s.text(x,495,small,muted,"The new version will run the next time you start AR.");
        } else {
            s.text(x,421,body,white,"Check for a new version of GhostGates Core.");
        }
        option(s,0,page==Page::Available?"Install Update":page==Page::Failed?"Try Again":"Check for Updates",row==0);
        if(!previous.empty()) option(s,1,"Restore version "+previous,row==1);
        if(page==Page::Ready || page==Page::Available)
            footer(s,"Checking for updates and downloading require Wi-Fi.");
    }
public:
    explicit Updates(Runner& runner):job(runner) {
        if(!job.busy()) begin(Action::Status);
    }
    ~Updates() {job.close();}
    bool step(Surface& s, Key key) {
        if(key==Key::Exit) return false;
        if(key==Key::Back) {
            if(page!=Page::Confirm) return false;
            row=0;
            select();
        } else if(page==Page::Busy) {
            // A press landing in the same frame as a reply cannot confirm it.
            refresh();
        } else if(key==Key::Up || key==Key::Down) {
            if(page==Page::Confirm || !previous.empty()) row=1-row;
        } else if(key==Key::OK) select();
        draw(s);
        return true;
    }
};
} // namespace wifi::update
