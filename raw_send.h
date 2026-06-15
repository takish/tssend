/*
 *
 */

#ifndef __RAW_SEND_H__
#define __RAW_SEND_H__

#define SHOSTFOUND  0x01
#define DHOSTFOUND  0x02
#define PORTFOUND   0x04
#define ARGSMIN     (PORTFOUND | SHOSTFOUND | DHOSTFOUND)

#define SAMPLE_MESSAGE "This is raw ip send test.\n"

/*
 * ワイヤフォーマット互換の IPv4 / UDP ヘッダ。
 * Linux の struct iphdr / struct udphdr はメンバ名が BSD(macOS) と異なり、
 * struct iphdr に至っては macOS に存在しない。OS 依存を避けるため、
 * 規格どおりのバイト並びを自前で定義して両プラットフォームで共有する。
 * ビットフィールドの順序は Linux の iphdr / BSD の struct ip と同じ
 * （version/ihl を上記の順で代入すればワイヤ上のバイトは一致する）。
 */
struct tx_iphdr {
#if defined(__BIG_ENDIAN__) || (defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
    unsigned char  version:4;
    unsigned char  ihl:4;
#else
    unsigned char  ihl:4;
    unsigned char  version:4;
#endif
    unsigned char  tos;
    unsigned short tot_len;
    unsigned short id;
    unsigned short frag_off;
    unsigned char  ttl;
    unsigned char  protocol;
    unsigned short check;
    unsigned int   saddr;
    unsigned int   daddr;
};

struct tx_udphdr {
    unsigned short source;
    unsigned short dest;
    unsigned short len;
    unsigned short check;
};

int
raw_udpip_init();

void
fill_udpip_hdr(char *packet,
	       char *src_host,
	       char *dst_host,
	       char *dport,
	       int p_len);

unsigned int
parse_cmdline(int argc, char *argv[], 
	      char *src_host, 
	      char *dst_host,
	      int  *dport);

unsigned long
translate_hostname(char *hostname);

#endif
