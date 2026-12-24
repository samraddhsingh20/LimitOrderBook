// bare TCP echo with different ways to wait
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <poll.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <thread>
#include <vector>
#include <string>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cstdlib>
using namespace std;
static long now(){return chrono::steady_clock::now().time_since_epoch().count();}
static void pin(int c){cpu_set_t s;CPU_ZERO(&s);CPU_SET(c,&s);pthread_setaffinity_np(pthread_self(),sizeof s,&s);}
static long segs(){FILE*f=fopen("/proc/net/snmp","r");char l[4096];long v[20]={};int k=0;while(fgets(l,4096,f))if(!strncmp(l,"Tcp:",4)&&k++==1)sscanf(l+4,"%ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld",v,v+1,v+2,v+3,v+4,v+5,v+6,v+7,v+8,v+9,v+10);fclose(f);return v[10];}
static void wait(int fd,char m){ if(m=='p'){pollfd p{fd,POLLIN,0};while(poll(&p,1,0)<=0);} else if(m=='i'){int n=0;while(ioctl(fd,FIONREAD,&n)==0&&n==0);} }
// 'r' spin on recv, 'p' poll then recv, 'i' FIONREAD then recv, 'b' blocking recv
int main(int c,char**v){string sm=c>1?v[1]:"r",cm=c>2?v[2]:"r";int rb=c>3?atoi(v[3]):0,A=c>4?atoi(v[4]):1,B=c>5?atoi(v[5]):3,qa=c>6?atoi(v[6]):-1;const int N=200000;
int l=socket(AF_INET,SOCK_STREAM,0);sockaddr_in a{};a.sin_family=AF_INET;a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);if(rb)setsockopt(l,SOL_SOCKET,SO_RCVBUF,&rb,4);bind(l,(sockaddr*)&a,sizeof a);listen(l,1);socklen_t n=sizeof a;getsockname(l,(sockaddr*)&a,&n);
int cl=socket(AF_INET,SOCK_STREAM,0);if(rb)setsockopt(cl,SOL_SOCKET,SO_RCVBUF,&rb,4);connect(cl,(sockaddr*)&a,sizeof a);int s=accept(l,0,0);
for(int fd:{cl,s}){int on=1;setsockopt(fd,IPPROTO_TCP,TCP_NODELAY,&on,4);if(qa>=0)setsockopt(fd,IPPROTO_TCP,TCP_QUICKACK,&qa,4);}
if(sm[0]!='b')fcntl(s,F_SETFL,O_NONBLOCK);if(cm[0]!='b')fcntl(cl,F_SETFL,O_NONBLOCK);
thread t([&]{pin(A);char b[4096];for(int i=0;i<N;){wait(s,sm[0]);ssize_t r=recv(s,b,4096,0);if(r>0){send(s,b,r,0);i++;}}});
pin(B);char b[4096]={};vector<int>rt;rt.reserve(N);long g0=segs();for(int i=0;i<N;i++){long t0=now();send(cl,b,24,0);do wait(cl,cm[0]);while(recv(cl,b,4096,0)<=0);rt.push_back(now()-t0);}t.join();long g1=segs();
sort(rt.begin(),rt.end());printf("F srv=%s cli=%s rcvbuf=%d cpus=%d,%d qa=%d p50 %d p90 %d p95 %d p99 %d p99.9 %d segs/rtt %.4f\n",sm.c_str(),cm.c_str(),rb,A,B,qa,rt[N/2],rt[N*9/10],rt[N/100*95],rt[N/100*99],rt[N/1000*999],double(g1-g0)/N);}
