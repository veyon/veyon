/* Test helper (not part of the plugin): stands in for ffmpeg.exe when the Windows build of the
 * plugin is tested under Wine. Wine cannot hand a Windows pipe to a native Linux process, so this
 * program forwards its arguments and everything it reads from stdin to a native bridge
 * (ffmpeg-bridge.py) over TCP, which runs the Linux ffmpeg and reports its exit code. */
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <io.h>
#include <fcntl.h>

static int sendAll(SOCKET s, const char* data, int size)
{
	while (size > 0)
	{
		const int n = send(s, data, size, 0);
		if (n <= 0) return 0;
		data += n; size -= n;
	}
	return 1;
}

int main(int argc, char** argv)
{
	WSADATA wsa;
	WSAStartup(MAKEWORD(2, 2), &wsa);

	SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = htons(17999);
	addr.sin_addr.s_addr = inet_addr("127.0.0.1");
	if (connect(s, (struct sockaddr*) &addr, sizeof(addr)) != 0)
	{
		fprintf(stderr, "ffmpeg stand-in: bridge not reachable\n");
		return 97;
	}

	/* header: total size, then the NUL-separated arguments */
	unsigned int headerSize = 0;
	for (int i = 1; i < argc; ++i) headerSize += (unsigned int) strlen(argv[i]) + 1;
	unsigned int netSize = htonl(headerSize);
	sendAll(s, (const char*) &netSize, 4);
	for (int i = 1; i < argc; ++i) sendAll(s, argv[i], (int) strlen(argv[i]) + 1);

	_setmode(0, _O_BINARY);
	static char buffer[1 << 20];
	for (;;)
	{
		const int n = _read(0, buffer, sizeof(buffer));
		if (n <= 0) break;
		if (!sendAll(s, buffer, n)) break;
	}
	shutdown(s, SD_SEND);

	/* reply: exit code followed by the error output of ffmpeg */
	unsigned int netCode = 0;
	int got = 0;
	while (got < 4)
	{
		const int n = recv(s, ((char*) &netCode) + got, 4 - got, 0);
		if (n <= 0) return 98;
		got += n;
	}
	for (;;)
	{
		const int n = recv(s, buffer, sizeof(buffer), 0);
		if (n <= 0) break;
		fwrite(buffer, 1, n, stderr);
	}
	closesocket(s);
	return (int) ntohl(netCode);
}
