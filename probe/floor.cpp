// raw TCP echo: 24-byte ping-pong, both sides spin on recv
#include <cstdlib>
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <poll.h>
#include <sys/epoll.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <thread>
#include <vector>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
using namespace std; using C=chrono::steady_clock;
static long now(){return C::now().time_since_epoch().count();}
static void pin(int c){cpu_set_t s;CPU_ZERO(&s);CPU_SET(c,&s);pthread_setaffinity_np(pthread_self(),sizeof s,&s);}
static int A=1,B=3,Q=-1;
static void opt(int fd,const char*cc){int on=1;setsockopt(fd,IPPROTO_TCP,TCP_NODELAY,&on,4);if(cc[0]!='-')if(setsockopt(fd,IPPROTO_TCP,TCP_CONGESTION,cc,strlen(cc)))perror("cc");fcntl(fd,F_SETFL,O_NONBLOCK);if(Q>=0)setsockopt(fd,IPPROTO_TCP,TCP_QUICKACK,&Q,4);}
int main(int c,char**v){if(c>2)A=atoi(v[2]);if(c>3)B=atoi(v[3]);if(c>4)Q=atoi(v[4]);const char*cc=v[1];int N=200000;int l=socket(AF_INET,SOCK_STREAM,0);sockaddr_in a{};a.sin_family=AF_INET;a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);bind(l,(sockaddr*)&a,sizeof a);listen(l,1);socklen_t n=sizeof a;getsockname(l,(sockaddr*)&a,&n);
int cl=socket(AF_INET,SOCK_STREAM,0);connect(cl,(sockaddr*)&a,sizeof a);int s=accept(l,0,0);opt(cl,cc);opt(s,cc);
thread t([&]{pin(A);char b[4096];for(int i=0;i<N;){ssize_t r=recv(s,b,4096,0);if(r>0){send(s,b,r,0);i++;}}});
pin(B);char b[4096]={};vector<int>rt,sd;for(int i=0;i<N;i++){long t0=now();send(cl,b,24,0);long t1=now();while(recv(cl,b,4096,0)<=0);rt.push_back(now()-t0);sd.push_back(t1-t0);}t.join();
for(auto*p:{&rt,&sd}){sort(p->begin(),p->end());printf("%s %s p50 %d p90 %d p99 %d p99.9 %d max %d\n",cc,p==&rt?"rtt ":"send",(*p)[N/2],(*p)[N*9/10],(*p)[N/100*99],(*p)[N/1000*999],p->back());}
// syscall cost
long t0=now();for(int i=0;i<200000;i++)recv(cl,b,4096,0);long t1=now();pollfd pf[3]={{cl,POLLIN,0},{s,POLLIN,0},{l,POLLIN,0}};for(int i=0;i<200000;i++)poll(pf,3,0);long t2=now();int e=epoll_create1(0);for(int f:{cl,s,l}){epoll_event ev{EPOLLIN,{}};epoll_ctl(e,EPOLL_CTL_ADD,f,&ev);}epoll_event ev[4];for(int i=0;i<200000;i++)epoll_wait(e,ev,4,0);long t3=now();printf("empty recv %ld poll3 %ld epoll %ld ns\n",(t1-t0)/200000,(t2-t1)/200000,(t3-t2)/200000);}
