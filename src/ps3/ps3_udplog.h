#ifndef SRB2_PS3_UDPLOG_H
#define SRB2_PS3_UDPLOG_H

#ifdef PS3_DEBUG
void PS3_UDPLog_Init(void);
void PS3_UDPLog_Send(const char *text);
int PS3_UDPLog_OwnsNet(void);
#else
#define PS3_UDPLog_Init() ((void)0)
#define PS3_UDPLog_Send(text) ((void)0)
#define PS3_UDPLog_OwnsNet() 0
#endif

#endif
