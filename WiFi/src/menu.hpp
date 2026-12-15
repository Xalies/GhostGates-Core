#pragma once
#include "client.hpp"
#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <cstdint>
#include <string>
#include <vector>

namespace wifi {

// The menu uses a 1920x1080 canvas. Text starts at the top of the line.
struct Surface {
    virtual ~Surface() = default;
    virtual void rect(int x,int y,int w,int h,uint32_t argb) = 0;
    virtual void text(int x,int y,int pixels,uint32_t argb,const std::string& s) = 0;
    virtual void rounded(int x,int y,int w,int h,int,uint32_t argb) { rect(x,y,w,h,argb); }
    virtual int width(int pixels,const std::string& s) { return int(s.size())*pixels*3/5; }
};

enum class Key { None, Up, Down, Left, Right, OK, Back, Exit };

struct MenuStyle {
    static constexpr uint32_t panel=0xf8151e20, line=0xff424b4d, selected=0xff060909;
    static constexpr uint32_t white=0xffffffff, muted=0xffd0d4d5, yellow=0xffffdb00;
    static constexpr int small=26, body=34, bold=36, title=52;
    static constexpr int left=418, right=1502;
    static void fit(Surface& s,int x,int y,int px,uint32_t color,std::string str,int max) {
        if (s.width(px,str)>max) {
            while (!str.empty() && s.width(px,str+"...")>max) str.pop_back();
            str+="...";
        }
        s.text(x,y,px,color,str);
    }
    static void end(Surface& s,int x,int y,int px,uint32_t color,const std::string& str) {
        s.text(x-s.width(px,str),y,px,color,str);
    }
    static void center(Surface& s,int x,int y,int px,uint32_t color,const std::string& str) {
        s.text(x-s.width(px,str)/2,y,px,color,str);
    }
    static void arrow(Surface& s,int x,int y,uint32_t color,int dir=1) {
        for (int i=-12;i<=12;++i) s.rect(x-dir*std::abs(i)-2,y+i,5,1,color);
    }
    static void focusBox(Surface& s,int x,int y,int w,int h) {
        s.rounded(x,y,w,h,9,yellow);
        s.rounded(x+3,y+3,w-6,h-6,6,selected);
    }
    static void heading(Surface& s,const std::string& name,const std::string& meta={}) {
        // The DJI sidebar ends at x=340. Start at the More panel's leading edge.
        s.rounded(356,90,1204,900,9,panel);
        arrow(s,left+10,171,white,-1);
        s.text(left+56,134,title,white,name);
        end(s,right-16,153,small,yellow,meta);
        s.rect(left,242,right-left,2,line);
    }
};

template<class C = Client>
class BasicMenu : private MenuStyle {
    using Clock = std::chrono::steady_clock;
    enum class Page { Available, Connection, Saved, Forget, Open, Password };
    Page page=Page::Available;
    C client;
    State state;
    Clock::time_point nextPoll{};
    int row=0, listRow=0, col=0, deck=0;
    Network target{};
    bool started=false;
    std::string notice;
    char secret[64]{};
    int length=0;
    // Keep network indices stable when a scan finishes or the user changes mode.
    static constexpr int connectionRow=-1, visible=5;

    // The font supports printable ASCII. Escape other SSID bytes for display
    // while leaving the actual network identifier intact for the service.
    static std::string label(const std::string& ssid) {
        std::string out;
        constexpr char hex[]="0123456789ABCDEF";
        for (unsigned char c : ssid) {
            if (c=='\\') out+="\\\\";
            else if (c>=' ' && c<='~') out+=char(c);
            else { out+="\\x"; out+=hex[c>>4]; out+=hex[c&15]; }
        }
        return out;
    }
    void hint(Surface& s,const std::string& str) const {
        if (notice.empty() && str.empty()) return;
        s.rect(left,867,right-left,2,line);
        fit(s,left+15,902,small,muted,notice.empty()?str:notice,right-left-30);
    }

    static const char* mode(bool automatic) {
        return automatic?"Connect automatically":"Connect on demand";
    }
    void connection(Surface& s) const {
        heading(s,"Connection");
        for (int i=0;i<2;++i) {
            int y=275+i*148;
            if (row==i) focusBox(s,left,y,right-left,132);
            s.text(left+28,y+16,body,white,mode(i==0));
            s.text(left+28,y+73,small,muted,i==0?
                   "When Wi-Fi starts, join the saved network.":
                   "Connect when an app asks. Disconnect when the last app finishes.");
            bool active=state.automatic==(i==0);
            int x=right-57;
            s.rounded(x-18,y+48,36,36,18,active?yellow:muted);
            if (active) {
                for (int j=0;j<8;++j) s.rect(x-12+j,y+64+j,5,4,selected);
                for (int j=0;j<14;++j) s.rect(x-5+j,y+71-j,5,4,selected);
            } else s.rounded(x-15,y+51,30,30,15,row==i?selected:panel);
        }
        hint(s,state.saved.empty()?"Select a secured network and enter its password.":
             "Saved network   "+label(state.saved));
    }
    bool saved(const Network& net) const {
        return net.security==Security::Wpa2 && !state.saved.empty() && net.ssid==state.saved;
    }
    bool connected(const Network& net) const { return state.connected && state.current==net.ssid; }
    void list(Surface& s) const {
        int n=int(state.networks.size());
        heading(s,"Available Networks",state.scanning && n?"Scanning...":"Wi-Fi");
        if (row==connectionRow) focusBox(s,left,255,right-left,78);
        s.text(left+28,270,body,white,"Connection");
        end(s,right-70,270,body,muted,mode(state.automatic));
        arrow(s,right-32,294,row==connectionRow?yellow:muted);
        s.rect(left,339,right-left,2,line);
        if (n==0) {
            std::string message=state.scanning?"Scanning...":state.status;
            if (message.empty()) message="No networks found";
            int px=s.width(body,message)>right-left?small:body;
            fit(s,std::max(left,960-s.width(px,message)/2),493,px,muted,message,right-left);
        }
        int first=std::clamp(row-visible/2,0,std::max(0,n-visible));
        for (int i=first;i<n && i<first+visible;++i) {
            const Network& net=state.networks[i];
            int y=348+83*(i-first);
            bool focus=i==row && !state.scanning && !state.busy;
            if (focus) focusBox(s,left,y,right-left,78);
            bool current=connected(net);
            std::string info;
            if (current) info="Connected";
            else if (net.security==Security::Unsupported) info="Unsupported";
            else if (net.security==Security::Open) info="Open";
            else if (saved(net)) info="Saved";
            else info="WPA2";
            int x=left+28;
            int bars=1+(net.dbm>=-80)+(net.dbm>=-70)+(net.dbm>=-58);
            for (int j=0;j<4;++j)
                s.rounded(x+j*11,y+48-8*j,8,9+8*j,2,j<bars?white:line);
            x+=69;
            fit(s,x,y+15,body,white,label(net.ssid),right-x-104-s.width(small,info));
            end(s,right-70,y+21,small,current?yellow:muted,info);
            if ((net.security==Security::Wpa2 || (net.security==Security::Open && state.automatic)) &&
                (!current || saved(net)))
                arrow(s,right-32,y+39,focus?yellow:muted);
        }
        if (n>visible) {
            int h=std::max(24,410*visible/n);
            s.rounded(right+18,348,5,410,2,line);
            s.rounded(right+18,348+(410-h)*first/(n-visible),5,h,2,muted);
        }
        if (!state.scanning && !state.busy) {
            if (row==n) focusBox(s,left,770,right-left,78);
            s.text(left+28,785,body,white,"Scan Again");
        }
        if (!state.automatic && row>=0 && row<n && state.networks[row].security==Security::Open &&
            !state.scanning && !state.busy)
            hint(s,"Only secured networks can be saved.");
        else hint(s,n?state.status:"");
    }

    void network(Surface& s) const {
        bool stored=page==Page::Saved, forget=page==Page::Forget;
        heading(s,stored?"Saved Network":forget?"Forget Network?":"Join Network?");
        fit(s,left+28,289,bold,white,label(target.ssid),right-left-56);
        bool current=connected(target);
        s.text(left+28,360,small,muted,stored?(current?"Connected":"WPA2"):
               forget?"The saved password will be removed from the goggles.":
                      "This network is open. It will not be saved.");
        bool forgetOnly=stored && current && state.automatic;
        const char* primary=stored?(state.automatic?"Connect":"Change password"):"Cancel";
        for (int i=0;i<2;++i) {
            if (forgetOnly && i==0) continue;
            int y=486+(forgetOnly?0:i*92);
            if (row==i) focusBox(s,left,y,right-left,78);
            s.text(left+28,y+15,body,white,i?(stored || forget?"Forget":"Join"):primary);
        }
        hint(s,"");
    }
    static void wipe(char* data,int n) {
        volatile char* p=data;
        while (n--) *p++=0;
    }
    void clear() { wipe(secret,sizeof(secret)); length=0; }
    void keyboard() {
        clear();
        deck=col=0;
        row=1;
        page=Page::Password;
    }
    static char character(int d,int r,int c) {
        static constexpr const char* keys[][4]={
            {"1234567890","qwertyuiop","asdfghjkl-","zxcvbnm._@"},
            {"1234567890","QWERTYUIOP","ASDFGHJKL-","ZXCVBNM._@"},
            {"1234567890","!@#$%^&*()","[]{}<>~\x60|\\","'\":;,?=+/-"}
        };
        return keys[d][r][c];
    }
    void password(Surface& s) const {
        heading(s,"Enter Password");
        fit(s,left+4,263,body,white,label(target.ssid),right-left-40);
        s.rounded(left,330,right-left,77,9,0xff0c1213);
        if (!length) s.text(left+24,350,small,muted,"Password");
        for (int i=0;i<length;++i) s.rounded(left+24+i*15,363,10,10,5,white);
        end(s,right-24,350,small,muted,std::to_string(length));
        const char* actions[]={deck==0?"ABC":"abc",deck==2?"ABC":"#+=","Space","Delete",
                               state.automatic?"Join":"Save"};
        for (int r=0;r<5;++r) {
            int w=r==4?218:109;
            for (int c=0;c<(r==4?5:10);++c) {
                bool focus=r==row && c==col;
                int x=left+w*c,y=435+r*82;
                bool join=r==4 && c==4;
                if (focus) focusBox(s,x,y,w-6,75);
                else s.rounded(x,y,w-6,75,9,0xff2b3436);
                std::string key=r==4?std::string(actions[c]):std::string(1,character(deck,r,c));
                auto color=join?(length>=8?yellow:0xff979d9e):white;
                center(s,x+(w-6)/2,y+14,body,color,key);
            }
        }
        hint(s,state.automatic?"8-63 characters or 64 hex digits. Saved on these goggles after joining.":
                               "Save without connecting. Wi-Fi disconnects when the last app finishes.");
    }
    static void move(int& pos,int count,int delta) {
        pos=count?(pos+count+delta)%count:0;
    }
    void complete(bool ok) {
        if (ok) { page=Page::Available; row=listRow; }
        else notice=state.automatic?"Could not join the network. Try again.":
                                    "Could not save the network. Try again.";
        nextPoll={};
    }
    void type(Key key) {
        if (key==Key::Up || key==Key::Down) {
            if (row==4) col*=2;
            move(row,5,key==Key::Up?-1:1);
            if (row==4) col/=2;
        } else if (key==Key::Right || key==Key::Left) {
            // The Goggles 3 reports the opposite horizontal key to the wearer's
            // movement. Correct only keyboard columns, including the action row.
            move(col,row==4?5:10,key==Key::Left?1:-1);
        } else if (key==Key::OK) {
            if (row!=4 || col==2) {
                if (length<64) secret[length++]=row==4?' ':character(deck,row,col);
                else notice="Password is full.";
            } else if (col==0) deck=deck==0?1:0;
            else if (col==1) deck=deck==2?1:2;
            else if (col==3 && length) secret[--length]=0;
            else if (col==4) {
                if (length<8) { notice="Enter at least 8 characters."; return; }
                if (length==64 && !std::all_of(secret,secret+length,[](unsigned char c){
                    return std::isxdigit(c)!=0;
                })) { notice="A 64-character key must be hexadecimal."; return; }
                std::string pass(secret,length);
                clear();
                bool ok=client.join(target.ssid,pass);
                wipe(pass.data(),int(pass.size()));
                complete(ok);
            }
        }
    }

    void scan() {
        if (!client.scan()) notice="Could not start scan. Try again.";
        row=0;
        nextPoll={};
    }
    void cancel() {
        clear();
        page=Page::Available;
        row=listRow;
        nextPoll={};
    }
    void choose(Key key) {
        int n=int(state.networks.size());
        if (key==Key::Up || key==Key::Down) {
            if (state.scanning || state.busy) { row=connectionRow; return; }
            int index=row-connectionRow;
            move(index,n+2,key==Key::Up?-1:1);
            row=index+connectionRow;
        } else if (key==Key::OK) {
            if (row==connectionRow) {
                listRow=row;
                page=Page::Connection;
                row=state.automatic?0:1;
                return;
            }
            if (state.scanning || state.busy) return;
            if (row==n) { scan(); return; }
            const Network& net=state.networks[row];
            if (connected(net) && !saved(net)) return;
            if (net.security==Security::Unsupported) {
                notice="This network uses an unsupported security type.";
                return;
            }
            target=net;
            listRow=row;
            if (saved(net)) { page=Page::Saved; row=state.automatic && connected(net)?1:0; }
            else if (net.security==Security::Wpa2) keyboard();
            else if (state.automatic) { page=Page::Open; row=0; }
        }
    }
    void confirm() {
        switch (page) {
        case Page::Connection:
            if (client.automatic(row==0)) cancel();
            else notice="Could not change connection mode. Try again.";
            break;
        case Page::Saved:
            if (row==1) { page=Page::Forget; row=0; }
            else if (state.automatic) complete(client.connect());
            else keyboard();
            break;
        case Page::Forget:
            if (row==0) { page=Page::Saved; row=1; }
            else if (client.forget()) cancel();
            else notice="Could not forget the network. Try again.";
            break;
        case Page::Open:
            if (row==0) cancel();
            else complete(client.join(target.ssid,{}));
            break;
        default: break;
        }
    }

public:
    BasicMenu()=default;
    BasicMenu(const BasicMenu&)=delete;
    BasicMenu& operator=(const BasicMenu&)=delete;
    ~BasicMenu() { clear(); }

    bool step(Surface& s,Key key) {
        if (key==Key::Exit) { clear(); return false; }
        if (key!=Key::None) notice.clear();
        // Resolve input against the last displayed frame. A scan completing
        // between frames must never substitute another network for a press.
        if (key==Key::Back) {
            if (page==Page::Available) return false;
            if (page==Page::Forget) { page=Page::Saved; row=1; }
            else if (page==Page::Password && saved(target)) { clear(); page=Page::Saved; row=0; }
            else cancel();
        } else if (!started) {
            started=true;
            scan();
        } else if (page==Page::Available) choose(key);
        else if (page==Page::Password) type(key);
        else if (key==Key::Up || key==Key::Down) {
            if (page!=Page::Saved || !state.automatic || !connected(target)) row=1-row;
        } else if (key==Key::OK) confirm();

        auto now=Clock::now();
        if (page==Page::Available && now>=nextPoll) {
            state=client.state();
            row=std::min(row,int(state.networks.size()));
            nextPoll=now+std::chrono::milliseconds(state.scanning || state.busy?300:800);
        }
        if (page==Page::Available) list(s);
        else if (page==Page::Connection) connection(s);
        else if (page==Page::Password) password(s);
        else network(s);
        return true;
    }
};

using Menu=BasicMenu<>;
} // namespace wifi
