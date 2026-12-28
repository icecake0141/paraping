/*
 * Copyright 2025 icecake0141
 * SPDX-License-Identifier: Apache-2.0
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * This file was created or modified with the assistance of an AI (Large Language Model).
 * Review required for correctness, security, and licensing.
 */
#include <assert.h>
#include <sys/types.h>
#include <sys/socket.h>

static int failure;
static int raw_attempts;

static int fake_socket(int family, int type, int protocol);
#define socket fake_socket
#define main helper_main
#include "../../src/native/ping_helper.c"
#undef main
#undef socket

static int fake_socket(int family, int type, int protocol) {
    assert(family == AF_INET && protocol == IPPROTO_ICMP);
    if (type == SOCK_RAW) {
        raw_attempts++;
        return 42;
    }
    assert(type == SOCK_DGRAM);
    errno = failure;
    return -1;
}

int main(void) {
    enum backend mode;
    failure = EACCES;
    assert(open_icmp(&mode) == 42 && mode == RAW_ICMP);
    failure = EPROTONOSUPPORT;
    assert(open_icmp(&mode) == 42 && mode == RAW_ICMP);
    failure = EMFILE;
    assert(open_icmp(&mode) == -1 && raw_attempts == 2);

    unsigned char packet[32] = {0x46};
    packet[8] = 57;
    packet[9] = IPPROTO_ICMP;
    unsigned char *echo = packet + 24;
    echo[4] = 0xab;
    echo[5] = 0xcd;
    echo[7] = 42;
    int ttl = -1;
    assert(reply_matches(echo, 8, LINUX_PING, 0xabcd, 42, &ttl) && ttl == -1);
    assert(reply_matches(packet, 32, DARWIN_PING, 0xabcd, 42, &ttl) && ttl == 57);
    assert(reply_matches(packet, 32, RAW_ICMP, 0xabcd, 42, &ttl));
    assert(!reply_matches(packet, 31, RAW_ICMP, 0xabcd, 42, &ttl));
    assert(!reply_matches(echo, 7, LINUX_PING, 0xabcd, 42, &ttl));
    assert(!reply_matches(echo, 8, LINUX_PING, 0xabce, 42, &ttl));
    assert(!reply_matches(echo, 8, LINUX_PING, 0xabcd, 43, &ttl));
    echo[0] = ICMP_ECHO;
    assert(!reply_matches(echo, 8, LINUX_PING, 0xabcd, 42, &ttl));
#ifdef __linux__
    struct msghdr msg = {0};
    assert(control_ttl(&msg) == -1);
    union { struct cmsghdr align; unsigned char data[CMSG_SPACE(sizeof(int))]; } buf;
    msg.msg_control = buf.data;
    msg.msg_controllen = sizeof(buf.data);
    struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
    c->cmsg_len = CMSG_LEN(sizeof(int));
    c->cmsg_level = IPPROTO_IP;
    c->cmsg_type = IP_TTL;
    memcpy(CMSG_DATA(c), &ttl, sizeof(ttl));
    assert(control_ttl(&msg) == 57);
    msg.msg_flags = MSG_CTRUNC;
    assert(control_ttl(&msg) == -1);
#endif
    return 0;
}
