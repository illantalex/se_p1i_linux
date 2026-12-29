/*
 * btsco.c -- open a call link (SCO) to Bluetooth headphones and hold it
 *
 * Usage: btsco ADDRESS
 *   Prints "call link open" and stays until it is killed, which closes the link; ends with 1
 *   when the link is refused or lost. No sound passes here: the Bluetooth chip has it on its
 *   PCM lines to the DSP (NOTES-modem-audio.md 12.64). The headphones have to be connected with
 *   their hands-free profile: "p1i-bt call" does both.
 *
 *   arm-linux-gnueabi-gcc -O2 -Wall -s -static -o btsco btsco.c
 */
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

/* From BlueZ's bluetooth.h and sco.h */
#define BTPROTO_SCO	2
struct sockaddr_sco {
	sa_family_t family;
	uint8_t addr[6];	/* the last byte first */
};

int main(int argc, char **argv)
{
	struct sockaddr_sco any = { .family = AF_BLUETOOTH }, peer = any;
	struct timeval timeout = { .tv_sec = 12 };
	struct pollfd p = { .events = POLLIN };
	char data[512];
	ssize_t n;

	if (argc != 2 || sscanf(argv[1], "%2hhx:%2hhx:%2hhx:%2hhx:%2hhx:%2hhx", &peer.addr[5],
				&peer.addr[4], &peer.addr[3], &peer.addr[2], &peer.addr[1],
				&peer.addr[0]) != 6) {
		fprintf(stderr, "usage: %s ADDRESS\n", argv[0]);
		return 2;
	}
	p.fd = socket(AF_BLUETOOTH, SOCK_SEQPACKET | SOCK_CLOEXEC, BTPROTO_SCO);
	if (p.fd < 0 || bind(p.fd, (struct sockaddr *)&any, sizeof(any))) {
		perror("SCO socket");
		return 1;
	}
	setsockopt(p.fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
	if (connect(p.fd, (struct sockaddr *)&peer, sizeof(peer))) {
		fprintf(stderr, "call link refused: %s\n", strerror(errno));
		return 1;
	}
	puts("call link open");
	fflush(stdout);
	do {
		poll(&p, 1, -1);
		n = read(p.fd, data, sizeof(data));
	} while (n > 0 || (n < 0 && errno == EINTR));
	fprintf(stderr, "call link lost: %s\n", n ? strerror(errno) : "closed by the other side");
	return 1;
}
