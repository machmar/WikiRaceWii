/* One question to the server and its answer. HTTP/1.0, so that the answer ends
   when the connection does and there is nothing to unpick. */
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "ui.h"

#define PATIENCE 25000                     /* ms; the server itself waits 12 s for Wikipedia, twice at most */
#define MOST (4 << 20)

char *http(const char *host, int port, const char *method, const char *path, const char *body, int *length) {
	struct sockaddr_in to = {0};
	static const char shape[] = "%s %s HTTP/1.0\r\nHost: %s:%d\r\nContent-Type: application/json\r\nContent-Length: %d\r\n\r\n%s";
	char *ask, *got = NULL, *start = NULL;
	int s, n, sent = 0, len = 0, room = 0, whole = 0;

	to.sin_family = AF_INET;
	to.sin_port = htons(port);
	to.sin_addr.s_addr = inet_addr(host);
	if (to.sin_addr.s_addr == INADDR_NONE) {
		struct hostent *found = gethostbyname(host);
		if (!found || !found->h_addr_list[0]) return NULL;
		memcpy(&to.sin_addr, found->h_addr_list[0], 4);
	}
	n = snprintf(NULL, 0, shape, method, path, host, port, (int)strlen(body), body);
	if (!(ask = malloc(n + 1))) return NULL;
	sprintf(ask, shape, method, path, host, port, (int)strlen(body), body);

	s = socket(AF_INET, SOCK_STREAM, 0);
	if (s < 0) { free(ask); return NULL; }
	if (connect(s, (struct sockaddr *)&to, sizeof to) >= 0) {
		while (sent < n) {
			int k = send(s, ask + sent, n - sent, 0);
			if (k <= 0) break;
			sent += k;
		}
		while (sent == n && len < MOST) {
			struct pollfd wait = {.fd = s, .events = POLLIN};
			int k;
			if (room - len < 8192) {
				char *more = realloc(got, room = room ? room * 2 : 32768);
				if (!more) break;
				got = more;
			}
			if (poll(&wait, 1, PATIENCE) <= 0) break;
			k = recv(s, got + len, room - len - 1 > 8192 ? 8192 : room - len - 1, 0);
			if (k < 0) break;
			if (k == 0) { whole = 1; break; }
			len += k;
		}
	}
	close(s);
	free(ask);
	if (whole && len) {
		got[len] = 0;
		start = strstr(got, "\r\n\r\n");
		char *size = strstr(got, "Content-Length: ");
		if (strncmp(got, "HTTP/1.", 7) || !strstr(got, " 200 ") || strstr(got, " 200 ") > got + 12 || !start) start = NULL;
		/* A connection that broke half way ends just like one that finished. */
		else if (size && size < start && atoi(size + 16) != got + len - (start + 4)) start = NULL;
	}
	if (!start) { free(got); return NULL; }
	*length = got + len - (start + 4);
	memmove(got, start + 4, *length + 1);
	return got;
}
