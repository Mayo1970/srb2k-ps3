#if defined(PS3_DEBUG) || defined(PS3_PROFILE)

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <arpa/inet.h>
#include <net/net.h>
#include <net/socket.h>
#include <netinet/in.h>
#include <sys/mutex.h>
#include <sysmodule/sysmodule.h>

#include "ps3_udplog.h"

#ifndef PS3_UDPLOG_HOST
#define PS3_UDPLOG_HOST "127.0.0.1"
#endif

#ifndef PS3_UDPLOG_PORT
#define PS3_UDPLOG_PORT 18194
#endif

static int udplog_socket = -1;
static int udplog_owns_net;
static sys_mutex_t udplog_mutex;
static struct sockaddr_in udplog_dest;

static void udplog_release_net(void)
{
	if (!udplog_owns_net)
		return;
	netDeinitialize();
	sysModuleUnload(SYSMODULE_NET);
	udplog_owns_net = 0;
}

void PS3_UDPLog_Init(void)
{
	sys_mutex_attr_t attr;
	unsigned int a, b, c, d;
	unsigned long ip;
	int sock;

	if (udplog_socket >= 0)
		return;
	if (sscanf(PS3_UDPLOG_HOST, "%u.%u.%u.%u", &a, &b, &c, &d) != 4)
		return;
	ip = ((a & 0xFF) << 24) | ((b & 0xFF) << 16) | ((c & 0xFF) << 8) | (d & 0xFF);

	memset(&udplog_dest, 0, sizeof udplog_dest);
	udplog_dest.sin_len = sizeof(struct sockaddr_in);
	udplog_dest.sin_family = AF_INET;
	udplog_dest.sin_port = htons(PS3_UDPLOG_PORT);
	udplog_dest.sin_addr.s_addr = htonl(ip);

	if (sysModuleLoad(SYSMODULE_NET) != 0)
		return;
	if (netInitialize() != 0)
	{
		sysModuleUnload(SYSMODULE_NET);
		return;
	}
	udplog_owns_net = 1;

	sysMutexAttrInitialize(attr);
	if (sysMutexCreate(&udplog_mutex, &attr) != 0)
	{
		udplog_release_net();
		return;
	}

	sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (sock < 0)
	{
		udplog_release_net();
		return;
	}
	udplog_socket = sock;
}

void PS3_UDPLog_Send(const char *text)
{
	if (udplog_socket < 0)
		return;
	if (sysMutexLock(udplog_mutex, 0) != 0)
		return;
	sendto(udplog_socket, text, strlen(text), 0,
		(const struct sockaddr *)&udplog_dest, sizeof udplog_dest);
	sysMutexUnlock(udplog_mutex);
}

int PS3_UDPLog_OwnsNet(void)
{
	return udplog_owns_net;
}

#endif
