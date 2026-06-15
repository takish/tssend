#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/time.h>
#include <sys/resource.h>
#include <netdb.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <netinet/ip.h>
#include <netinet/udp.h>
#include <signal.h>
#include <unistd.h>
#include <poll.h>
#include <ncurses.h>

//#define RTC

#define UNSPEC

#include "rtc.h"
#include "raw_send.h"

//#include "sock.h"
#if 0
#include<linux/spinlock.h>
#include<linux/mc146818rtc.h>
#endif

#define DEFAULT_PL 1400
#define MAX_PL 2000
#define RTC_DEFAULTS_HZ 8192
#define TIMEOUT_SEC 1
#define TIMEOUT_USEC 0
#define DEFAULT_PKT_NUM 1024
#define SECOND 1000000 //usec

// MODE
#define SERVER 0
#define CLIENT 1

#define RECV_NUM 100
#define INTVAL 30

#define SEQ_MAX 65000
#define SOCK_BUFLEN 1024*200

int send_sock_create(const char *host, const char *serv, 
		     void ** saptr, socklen_t *lenp);
int recv_sock_create(const char *host, const char *serv, 
		     socklen_t *addrlenp);
void client(int hcnt, char *hname[], char *port, int vseed, int pkt_num, char *send_addr, int ttl);
void server(char *port, char *m_addr);

struct packet{
	unsigned char pt;
	unsigned long long time;
	unsigned long seq;
	char payload[MAX_PL];
};

struct packet pkt;

struct itimerval timer;

// external value
long pkt_count = 0;
long send_drop = 0;   /* ENOBUFS 等でスキップした送信数（インターバルごとにリセット） */
int mode = CLIENT;
int fract_lost;
int fract_cnt;
int burst_lost;
int burst_cnt;
static int cumulate_lost = 0;
static int cumulate_cnt = 0;
//int payload;
int change;
int p_len = DEFAULT_PL;
long jitter = 0;

/* TUI / イベントループ制御 ----------------------------------------------- */
/* SIGALRM ハンドラは描画を直接行わず、このフラグを立てるだけにする。
   ncurses の描画関数は async-signal-safe ではないため、実際の描画は
   通常コンテキスト（client/server ループ内）から行う。 */
volatile sig_atomic_t g_tick = 0;
volatile sig_atomic_t g_quit = 0;
int g_tui = 0;            /* -G 指定で 1。ncurses ダッシュボード表示 */

/* ヘッダ表示用のメタ情報（描画関数から参照する） */
const char *g_dest = "-";
const char *g_port = "-";

/* レート履歴リングバッファ（直近 HIST_LEN 秒ぶんの送信レート[Mbps]） */
#define HIST_LEN 60
double rate_hist[HIST_LEN];
int hist_pos = 0;
int hist_filled = 0;

/* Ctrl-C (SIGINT): 終了フラグを立てるだけ。
   実際の終了処理（ncurses の endwin 等）はループ側で行う。
   ハンドラ内で endwin/_exit すると端末状態が壊れる/非async-safe なため。 */
void intr_handler(int n){
    (void)n;
    g_quit = 1;
}

/* SIGUSR1: 測定を止めずに統計カウンタだけリセットする（旧 Ctrl-C の挙動） */
void reset_handler(int n){
    (void)n;
    cumulate_lost = 0;
    cumulate_cnt = 0;
    jitter = 0;
}

void update_handler(int n){
}

/* SIGALRM ハンドラ：描画はせず「1秒経過した」合図を立てるだけ。 */
void
display_log(int sig){
	(void)sig;
	g_tick = 1;
}

/* レート履歴リングバッファへ1サンプル追加 */
static void
push_rate(double mbps){
	rate_hist[hist_pos] = mbps;
	hist_pos = (hist_pos + 1) % HIST_LEN;
	if(hist_pos == 0) hist_filled = 1;
}

/* ncurses クライアントダッシュボードの描画（Phase 2 で実装） */
void render_tui_client(const char *timep, double mbps, long sent, long dropped);

/* 統計のスナップショット＋リセット＋描画。
   旧 display_log の本体をシグナルハンドラの外（通常コンテキスト）へ移設したもの。
   ncurses 描画も printf もここから安全に呼べる。 */
void
collect_and_render(void){
	time_t	t;
	char	timep[30];
	static int cnt;
	static int int_lost = 0;
	static int int_cnt = 0;
	double loss_rate = 0.0;
	double cumu_loss_rate = 0.0;
	static int start = 0;

	time(&t);
	strcpy(timep, ctime(&t));
	timep[strlen(ctime(&t)) - 6] = '\0';

	switch(mode)
	{
	case SERVER:
		if(cumulate_lost != 0){
			cumu_loss_rate = (float)cumulate_lost/(cumulate_lost + cumulate_cnt) * 100;
		}

		if(cnt % INTVAL == 0){
			if(start != 0){
			printf("# \n");
				printf("# Interval Report [%d sec]\n", INTVAL);
				printf("#  Cumulative Lost:%6d Cumulative Packet:%6d  Packet Loss Rate:%2.2f %% \n",
				int_lost, int_cnt, (float)int_lost/(int_lost + int_cnt) * 100);
				printf("# \n");
			}
				start = 1;

			printf("[  time  ]   Fract Lost   Fract Recv    Total Lost   Jitter[ms]  Loss Rate[%%]\n");
			printf("----------+-------------+------------+--------------+----------+----------\n");
			int_cnt = 0;
			int_lost = 0;
			cnt = 0;
			cumulate_lost = 0;
			cumulate_cnt = 0;
			loss_rate += cumu_loss_rate;
		} 
			printf("[%s] %4d(%3d,%3d)    %4d(%3d)      %6d      %2.3f      %.2f\n",
		timep + 11, fract_lost, burst_lost, burst_cnt, fract_cnt, change, cumulate_lost, (float)jitter/1000 , cumu_loss_rate);
		cumulate_lost += fract_lost;
		cumulate_cnt += fract_cnt;
		int_lost += fract_lost;
		int_cnt += fract_cnt;
		fract_cnt = 0;
		fract_lost = 0;
		burst_lost = 0;
		burst_cnt = 0;
		cnt++;
	break;
	case CLIENT:
	{
		/* Sent は ENOBUFS で捨てた分を除いた「アプリが実際に送出した数」。
		   レート(Mbps)もこの実送信数で算出する。ただしこれはアプリから
		   sendto() が成功した数であって、ドライバ/リンク層でさらに落ちた分は
		   見えない。ワイヤ上の真値は netstat -ib 等の IF カウンタで要確認。 */
		long sent = pkt_count - send_drop;
		double mbps = (double)(sent*p_len*8)/1024/1024;
		push_rate(mbps);

		if(g_tui){
			render_tui_client(timep + 11, mbps, sent, send_drop);
		} else {
			if(cnt % INTVAL == 0){
				printf("[ time  ]     Sending Rate        Sent      Dropped    Payload \n");
				printf("----------+------------------+----------+----------+---------------\n");
				cnt = 0;
			}
			printf("[%s]     %.2f (Mbps)        %4ld      %4ld      %4d (byte)\n",
			timep + 11, mbps, sent, send_drop, p_len);
		}
		pkt_count = 0;
		send_drop = 0;
		cnt++;
	}
	break;
	}
	/* パイプ/リダイレクト時はブロックバッファになり、_exit で失われる。
	   定期ログは毎回フラッシュして確実に出力する。 */
	if(!g_tui) fflush(stdout);
}

/* ncurses 初期化／後始末 ------------------------------------------------- */
void
tui_init(void){
	initscr();
	cbreak();
	noecho();
	curs_set(0);
	nodelay(stdscr, TRUE);   /* getch() を非ブロッキングに */
	keypad(stdscr, TRUE);    /* KEY_RESIZE 等を受け取る */
	if(has_colors()){
		start_color();
		use_default_colors();
		init_pair(1, COLOR_GREEN,  -1);
		init_pair(2, COLOR_YELLOW, -1);
		init_pair(3, COLOR_CYAN,   -1);
		init_pair(4, COLOR_RED,    -1);
	}
}

void
tui_teardown(void){
	if(g_tui){
		endwin();
	}
}

/* 水平ゲージを描く（0.0〜1.0 を width 文字で表現） */
static void
draw_gauge(int y, int x, int width, double frac, int pair){
	int i, fill;
	if(frac < 0) frac = 0;
	if(frac > 1) frac = 1;
	fill = (int)(frac * width + 0.5);
	mvaddch(y, x, '[');
	for(i = 0; i < width; i++){
		if(i < fill){
			if(has_colors()) attron(COLOR_PAIR(pair));
			addch(ACS_CKBOARD);
			if(has_colors()) attroff(COLOR_PAIR(pair));
		} else {
			addch(' ');
		}
	}
	addch(']');
}

/* 直近 HIST_LEN 秒のレート履歴をスパークライン（縦棒）で描く */
static void
draw_sparkline(int y, int x, int width){
	static const char *bars[] = {" ", ".", ":", "-", "=", "+", "*", "#"};
	int n = hist_filled ? HIST_LEN : hist_pos;
	int i;
	double max = 0.0;

	for(i = 0; i < n; i++){
		if(rate_hist[i] > max) max = rate_hist[i];
	}
	if(max <= 0.0) max = 1.0;

	/* 右端が最新になるよう、古い順に width 本ぶん表示する */
	int show = (n < width) ? n : width;
	for(i = 0; i < show; i++){
		/* リングバッファ上の論理インデックス（古い→新しい） */
		int idx = (hist_pos - show + i + HIST_LEN) % HIST_LEN;
		double v = rate_hist[idx];
		int level = (int)(v / max * 7 + 0.5);
		if(level < 0) level = 0;
		if(level > 7) level = 7;
		if(has_colors()) attron(COLOR_PAIR(1));
		mvprintw(y, x + (width - show) + i, "%s", bars[level]);
		if(has_colors()) attroff(COLOR_PAIR(1));
	}
}

/* クライアントモードの ncurses ダッシュボード本体 */
void
render_tui_client(const char *timep, double mbps, long sent, long dropped){
	int row = 0;
	int width, height;
	double drop_frac = (sent + dropped > 0)
		? (double)dropped / (sent + dropped) : 0.0;

	getmaxyx(stdscr, height, width);
	(void)height;
	erase();

	/* タイトル */
	if(has_colors()) attron(COLOR_PAIR(3) | A_BOLD);
	mvprintw(row++, 2, "tssend — CLIENT dashboard");
	if(has_colors()) attroff(COLOR_PAIR(3) | A_BOLD);
	row++;

	/* メタ情報 */
	mvprintw(row++, 2, "Target : %-20s  Port : %s", g_dest, g_port);
	mvprintw(row++, 2, "Payload: %d byte                Time : %s", p_len, timep);
	row++;

	/* 現在レート（大きめ表示） */
	if(has_colors()) attron(COLOR_PAIR(1) | A_BOLD);
	mvprintw(row++, 2, "Sending Rate : %8.2f Mbps", mbps);
	if(has_colors()) attroff(COLOR_PAIR(1) | A_BOLD);
	row++;

	/* スパークライン */
	{
		int gw = (width - 12 < HIST_LEN) ? width - 12 : HIST_LEN;
		if(gw < 1) gw = 1;
		mvprintw(row, 2, "History:");
		draw_sparkline(row, 11, gw);
		row += 2;
	}

	/* カウンタ */
	mvprintw(row++, 2, "Sent    : %ld", sent);
	if(has_colors()) attron(COLOR_PAIR(4));
	mvprintw(row++, 2, "Dropped : %ld", dropped);
	if(has_colors()) attroff(COLOR_PAIR(4));
	row++;

	/* Dropped 率ゲージ */
	mvprintw(row, 2, "Drop %% ");
	draw_gauge(row, 11, (width - 24 > 10) ? width - 24 : 10,
		drop_frac, drop_frac > 0.1 ? 4 : 2);
	mvprintw(row, width - 9, "%5.1f%%", drop_frac * 100);
	row += 2;

	/* フッター（操作ヘルプ） */
	if(has_colors()) attron(A_DIM);
	mvprintw(row, 2, "[q] quit   [r] reset counters");
	if(has_colors()) attroff(A_DIM);

	refresh();
}

void
usage(void)
{
	printf("Usage: tssend [options ... ] dest_addr\n");
	printf("\n");
	printf("options\n");
	printf("\t-s\tRun server mode\n");
	printf("\t-b\tSet bandwidth[Mbps]\n");
	printf("\t-l\tSet payload length (default 1400)\n");
	printf("\t-p\tSet sending port\n");
	printf("\t-P\tSet receive port\n");
	printf("\t-v\tvariable width [Mbps]\n");
	printf("\t-n\tSet packet count per sec\n");
	printf("\t-m\tSet multicast addr for joining\n");
	printf("\t-t\tSet multicast ttl\n");
	printf("\t-a\tAppend dest addr\n");
	printf("\t-r\tFor fake source addr\n");
	printf("\t-G\tncurses dashboard (TUI) mode\n");
	exit(-1);
}

#define OPTSTRING "r:sp:l:v:n:a:m:P:t:b:Gh"

/*
 * getopt は Linux(GNU) では操作対象（非オプション）の後ろに置かれたオプションも
 * 並び替えて解釈するが、macOS(BSD) は最初の非オプションでパースを打ち切る。
 * 挙動を揃えるため、getopt を呼ぶ前に argv を「オプション群 → 操作対象」へ
 * 並び替えておく。optstring を見て、引数を取るオプションは次トークンも連れて移動する。
 */
static void
permute_args(int argc, char *argv[], const char *optstring)
{
	char *operands[argc];
	int n_op = 0;
	int i, w = 1;

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--") == 0) {
			/* これ以降はすべて操作対象として扱う */
			for (i++; i < argc; i++)
				operands[n_op++] = argv[i];
			break;
		}
		if (argv[i][0] == '-' && argv[i][1] != '\0') {
			const char *p = strchr(optstring, argv[i][1]);
			argv[w++] = argv[i];
			/* "-t 16" のように引数が別トークンなら一緒に前へ移す */
			if (p && p[1] == ':' && argv[i][2] == '\0' && i + 1 < argc)
				argv[w++] = argv[++i];
		} else {
			operands[n_op++] = argv[i];
		}
	}
	for (i = 0; i < n_op; i++)
		argv[w++] = operands[i];
}

int
main(int argc, char *argv[]) {

	char *hname[2];
	char *m_addr = NULL;
	char *port = "9000";
	char *serv_port = "9000";
	int sw;
	int pkt_num = DEFAULT_PKT_NUM;
	int hcnt = 1;
	int vseed = 0;
	int band = 0;
	char *send_addr = NULL;   /* -r 指定時のみ偽装ソースアドレス文字列が入る */
	int ttl;

	signal(SIGALRM, display_log);

	timer.it_interval.tv_sec = TIMEOUT_SEC;
	timer.it_interval.tv_usec = TIMEOUT_USEC;
	timer.it_value.tv_sec = TIMEOUT_SEC;
	timer.it_value.tv_usec = TIMEOUT_USEC;

	setitimer(ITIMER_REAL, &timer, NULL);

	/* 操作対象の後ろに置かれたオプションも拾えるよう argv を並び替える（BSD/GNU 差の吸収） */
	permute_args(argc, argv, OPTSTRING);

	while((sw = getopt(argc, argv, OPTSTRING)) != EOF){
		switch(sw){
			case 's':
				mode = SERVER;
				break;
			case 'b':
				band = atoi(optarg);
				break;
			case 'l':
				p_len = atoi(optarg);
				break;
			case 'p':
				port = optarg;
			break;
			case 'P':
				serv_port = optarg;
			break;
			case 'v':
				vseed = atoi(optarg);
			break;
			case 'n':
				pkt_num = atoi(optarg);
			break;
			case 'm':
				m_addr = optarg;
			break;
			case 't':
				ttl = atoi(optarg);
			break;
			case 'a':
				hname[1] = optarg;
			hcnt++;
			break;
			case 'r':
				send_addr = optarg;
			break;
			case 'G':
				g_tui = 1;
			break;
			case 'h':
			default:
				usage();
			break;
		}
	}

	if(argc < 2){
		usage();
	}

	argc -= optind;
	argv += optind;

#ifdef RTC
    if(geteuid() != 0){
        fprintf(stderr,"#\n# This program requires superuser privilege.\n# You must have \"root\" privilege to execute this program.\n#\n");
        exit(0);
    }
#endif

	if((argc < 1)&&(mode == CLIENT)){
		printf("Please indicate destination address!\n");
		exit(-1);
	}

	hname[0] = argv[0];
//	payload = p_len;

	setpriority(PRIO_PROCESS, 0, -20);

	signal(SIGINT, intr_handler);
	signal(SIGUSR1, reset_handler);
	signal(SIGHUP, update_handler);
 
	if(mode == CLIENT){     
			if(band > 0){
					band = band * 1024 * 1024 / 8;

					if(p_len != DEFAULT_PL){
							pkt_num = band / p_len;
					}
					else if(pkt_num != DEFAULT_PKT_NUM){
							p_len = band / pkt_num;
					} else {
						pkt_num = band / DEFAULT_PL;
					}
//					printf("%d %d\n", p_len, pkt_num);
			}
			client(hcnt,hname,port,vseed,pkt_num,send_addr,ttl);
	}

	if(mode == SERVER){
			server(serv_port, m_addr);
	}
}

void show_client_init(char *port, int pkt_num, int p_len){
    printf("#\n");
	printf("# [ Client Mode ]\n");
	printf("# Send port : %s\n", port);
	printf("# Packet/sec : %d\n", pkt_num);
	printf("# Payload size : %d byte\n",p_len);
    printf("#\n");
}

void client(int hcnt, char *hname[], char *port, int vseed, int pkt_num, char *send_addr, int ttl){
    unsigned long long base = 0, now = 0, bef = 0;
	static int new_set = 0;
	int i, j;
	int ssock[2], gai_error;
	struct sockaddr *your_addr[2];
	socklen_t your_adlen[2];
	int sock_buflen;
	struct timeval gtod;
	int vpkt = 0;
	int intval = 1;
	int seq;
	int rtc;
	char packet[2][1500];
	struct sockaddr_in dest_sin;
	struct timeval tv;
	unsigned long lTTL = 1;

#ifdef RTC
	rtc = open_rtc(RTC_DEFAULTS_HZ);
#endif
	g_dest = hname[0];
	g_port = port;

	/* TUI モードでは printf すると ncurses 画面が壊れるため初期化のみ。 */
	if(g_tui){
		tui_init();
	} else {
		show_client_init(port, pkt_num, p_len);
	}

	memset(&pkt, 0, sizeof(struct packet));

	sock_buflen = SOCK_BUFLEN;

	for(i = 0; i < hcnt; i++){
		if(send_addr){
			ssock[i] = raw_udpip_init();
			fill_udpip_hdr(packet[i], send_addr, hname[i], port, p_len); 
		} else {
			ssock[i] = send_sock_create(hname[i], port, (void **)&your_addr[i], &your_adlen[i]);
			setsockopt(ssock[i], SOL_SOCKET, SO_SNDBUF, &sock_buflen, sizeof(sock_buflen));
			if(ttl>lTTL){
				lTTL = (unsigned long)ttl;
				if (setsockopt(ssock[i], IPPROTO_IP, IP_MULTICAST_TTL, (void *)&lTTL, sizeof(lTTL)) < 0){
      				perror("Set TTL failed");
		  		}
			}
//		if((connect(ssock[i], (struct sockaddr *)&your_addr[i], your_adlen[i])) < 0) 
//				perror("connect failed\n");
		}
	}


	gettimeofday(&gtod, NULL);
	base = gtod.tv_sec*1E6 + gtod.tv_usec;
	now = base;
	bef = base;

	while(1) {
		/* 1秒ティック：統計のスナップショット＋描画＋カウンタリセット。
		   旧コードは SIGALRM ハンドラ内で行っていたが、ncurses を安全に
		   呼ぶため通常コンテキスト（このループ）へ移設した。 */
		if(g_tick){
			g_tick = 0;
			collect_and_render();
		}

		/* TUI のキー入力（非ブロッキング） */
		if(g_tui){
			int ch = getch();
			if(ch == 'q' || ch == 'Q'){
				g_quit = 1;
			} else if(ch == 'r' || ch == 'R'){
				cumulate_lost = 0; cumulate_cnt = 0; jitter = 0;
				hist_pos = 0; hist_filled = 0;
				memset(rate_hist, 0, sizeof(rate_hist));
			} else if(ch == KEY_RESIZE){
				/* 次ティックで再描画されるので何もしない */
			}
		}

		/* SIGINT / q による終了要求 */
		if(g_quit){
			break;
		}

#ifdef RTC
		if(vseed){
			vpkt = random() % vseed;
		}

		for(i = 1; i <= 12; i++){
			if((pkt_num + vpkt) <= (2 << i)){
					intval = RTC_DEFAULTS_HZ/(2 << i);
					break;
			}
		}

		for(j = 0; j < RTC_DEFAULTS_HZ; j++){
			if((j % intval) == 0){
#endif
/*				for(i = 0;i < p_len; i++){
					pkt.payload[i] = random() & 0xff;
				}
*/
				bef = now;
				pkt.time = now - base;
				pkt.seq = seq;

				if(seq < 100 && new_set ==0){
					pkt.pt = 33;
					new_set = 1;
				} else {
					pkt.pt = 44;
				}

				if(pkt_count < (pkt_num + vpkt)){
					if(pkt_count == 0){
						pkt.pt = 32;
					}

					for(i = 0;i < hcnt; i++){
						if(send_addr){
							memcpy(packet[i] + sizeof(struct tx_udphdr) + sizeof(struct tx_iphdr), &pkt, p_len);
							dest_sin.sin_family = AF_INET;
							dest_sin.sin_addr.s_addr = inet_addr(hname[i]);
							if(sendto(ssock[i], &packet[i], p_len + sizeof(struct tx_udphdr) + sizeof(struct tx_iphdr), 0, (struct sockaddr *)&dest_sin, sizeof(dest_sin)) < 0) {
							/* ENOBUFS は送信キュー溢れによる一時的な背圧（特に macOS）。
							   致命的ではないのでこのパケットは捨てて送信を継続する。 */
							if(errno == ENOBUFS){ send_drop++; continue; }
							fprintf(stderr, "sendto failed: %s\n", strerror(errno));
							exit(1);
						}
						} else {
						if(sendto(ssock[i], &pkt, p_len, 0, your_addr[i], your_adlen[i]) < 0) {
							if(errno == ENOBUFS){ send_drop++; continue; }
							fprintf(stderr, "unspec sendto failed: %s\n", strerror(errno));
							exit(1);
						}
						}
/*						if(send(ssock[i], &pkt, p_len, 0) < 0){
							printf("send failed\n");
							exit(1);
						}
						*/
					}

//printf("%d %d\n",seq,intval);
					seq++;
					pkt_count++;

					if(seq == SEQ_MAX){
						seq = 0;
					}
				}
#ifdef RTC
			}
				wait_rtc(rtc);
		}
#endif
	}
	for(i = 0; i < hcnt; i++){
		close(ssock[i]);
	}
	tui_teardown();   /* TUI 時は端末状態を復元してから戻る */
}

void show_server_init(char *port){
    printf("#\n");
    printf("# [ Server Mode ]\n");
	printf("# Receive Port : %s\n", port);
    printf("#\n");
}

void server(char *port, char *m_addr){
    long long base = 0, now = 0, int_sec = 0, fract_jit = 0;
	int last_seq;
	int fract_burst = 0;
	static int intval_cnt = 0;
	int last_buf;
	int rsock;
	socklen_t your_adlen;
	int sock_buflen;
	struct ip_mreq multicastRequest;
	int i;
	struct addrinfo hints;
	socklen_t length = sizeof(hints);
	struct timeval gtod;
	int buffer[RECV_NUM];
	int rc;

	/* TUI ダッシュボードは現状クライアントモードのみ対応。
	   server + -G はテキスト表示にフォールバックする（Phase 4 で対応予定）。 */
	if(g_tui){
		fprintf(stderr, "# -G (TUI) is client-only for now; falling back to text output.\n");
		g_tui = 0;
	}

    show_server_init(port);

	sock_buflen = SOCK_BUFLEN;

#ifdef UNSPEC
    rsock = recv_sock_create(NULL, port, &your_adlen);
#else
	rsock = ServerSocketU(port,-1);
#endif
    setsockopt(rsock, SOL_SOCKET, SO_RCVBUF, &sock_buflen, sizeof(sock_buflen));

    if(m_addr){
        /* indicate multicast group */
          multicastRequest.imr_multiaddr.s_addr = inet_addr(m_addr);
          /* Accept multicast from interface */
          multicastRequest.imr_interface.s_addr = htonl(INADDR_ANY);
          /* Join the multicast group */
          if (setsockopt(rsock, IPPROTO_IP, IP_ADD_MEMBERSHIP, (void *)&multicastRequest, sizeof(multicastRequest)) < 0){
      		perror("JOIN failed");
          }

      }

	if(recvfrom(rsock, &pkt, sizeof(pkt),0,
			(struct sockaddr *)&hints, &length) < 0) exit(1);

//	if((connect(rsock, (struct sockaddr *)&hints, length)) < 0) exit(1);

    while(1){

		/* 1秒ティック：統計表示（旧 SIGALRM ハンドラから移設）。
		   流入ストリームを受けている間 recv が回るので、ティック後
		   最初に届いたパケットのタイミングで描画される。
		   完全な poll() 化（無流入時・キー入力対応）は今後の拡張。 */
		if(g_tick){
			g_tick = 0;
			collect_and_render();
		}
		if(g_quit){
			break;
		}

		rc = recv(rsock, &pkt, sizeof(pkt), 0);

		if(rc < 0){
			/* SIGALRM 等で中断された場合はループ先頭でティック処理して継続 */
			if(errno == EINTR) continue;
			perror("recv failed");
		}

		fract_cnt++;

		if(pkt.pt == 32){
			gettimeofday(&gtod, NULL);
			now = gtod.tv_sec*1E6 + gtod.tv_usec;
			int_sec = now - base;
				if(int_sec > SECOND){
					fract_jit = int_sec - SECOND;
				} else {
					fract_jit = SECOND - int_sec;
				}
				if(fract_jit < (SECOND/2)) {
					jitter = (jitter * 7 / 8) + fract_jit / 8;
				}
			base = now;
		}

/*		if(pkt.seq == 0){
			base = gtod.tv_sec*1E6 + gtod.tv_usec - pkt.time;
		}
		now = gtod.tv_sec*1E6 + gtod.tv_usec;
*/

		if(pkt.pt == 33){
			fract_lost = 0;
			fract_cnt = 0;
			last_seq = pkt.seq - 1;
		}
//      printf("%lld %lld %ld\n",pkt.time, now - base, pkt.seq);

//	      	buffer[pkt.seq % RECV_NUM] = 0;
		buffer[pkt.seq % RECV_NUM] = intval_cnt;
		intval_cnt++;

		if(pkt.seq % RECV_NUM == 0){
			for(i = 0; i < RECV_NUM; i++){
				if(buffer[i] < 0){
//							printf("%d\n", pkt.seq);
					fract_lost++;
					fract_burst++;
				} else {
					if(fract_burst > burst_lost){
						burst_lost = fract_burst;
					}

					if(fract_burst > 1){
						burst_cnt++;
					}

					fract_burst = 0;

					if((last_buf + 1) == buffer[i]){
						change++;
					}
						last_buf = buffer[i];
					}
				}

				for(i = 0; i < RECV_NUM; i++){
					buffer[i] = -1;
				}

				intval_cnt = 0;
				change = 0;
			}

/*      if((pkt.seq - 1) != last_seq){
			  fract_lost++;
	  } else {
			  fract_cnt++;
	  }
	  */
			last_seq = pkt.seq;
		}
}

int send_sock_create(const char *host, const char *serv, void ** saptr, 
socklen_t *lenp)
{
  int sofd, n;
  struct addrinfo hints, *res, *ressave;
  
  memset(&hints, 0, sizeof(struct addrinfo));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_DGRAM;
  
  if((n = getaddrinfo(host, serv, &hints, &res)) != 0)
    {
      fprintf(stderr,"error_getaddrinfo %s %s %s\n", host, serv, 
gai_strerror(n));
      exit(1);
    }
  ressave = res;
  
  do {
    sofd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if(sofd >= 0)
      {
		break;
      }
	if(connect(sofd, res->ai_addr, res->ai_addrlen) < 0){
		perror("connect failed\n");
		close(sofd);
		sofd = -1;
		continue;
	}

  }while((res = res->ai_next) != NULL);
  
  if(res == NULL)
    {
      fprintf(stderr,"send sock error for %s %s\n", host, serv);
    }
  *saptr = (struct ai_addrlen *)malloc(res->ai_addrlen);
  memcpy(*saptr, res->ai_addr, res->ai_addrlen);
  *lenp = res->ai_addrlen;
  
  freeaddrinfo(ressave);
  return(sofd);
}

int recv_sock_create(const char *host, const char *serv, socklen_t 
*addrlenp)
{
  int sofd, n;
  struct addrinfo hints, *res, *ressave;
  
  memset(&hints, 0, sizeof(struct addrinfo));
  hints.ai_flags = AI_PASSIVE;
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_DGRAM;
  
  if((n = getaddrinfo(host, serv, &hints, &res)) != 0)
    {
      fprintf(stderr,"error_getaddrinfo %s %s %s\n", host, serv, 
gai_strerror(n));
      exit(1);
    }
  ressave = res;

  do {
    sofd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if(sofd < 0)
      {
continue;
      }
    if(bind(sofd, res->ai_addr, res->ai_addrlen) == 0)
      {
break;
      }
    
    close(sofd);
  }while((res = res->ai_next) != NULL);
  
  if(res == NULL)
    {
      fprintf(stderr,"send sock error for %s %s\n", host, serv);
    }
  
  if(addrlenp)
    {
      *addrlenp = res->ai_addrlen;
    }
  
  freeaddrinfo(ressave);
  return(sofd);
}
