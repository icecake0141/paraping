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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <netinet/ip_icmp.h>
/* Note: <linux/icmp.h> removed to avoid struct icmphdr redefinition conflict */
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/time.h>
#include <errno.h>

#define PACKET_SIZE 64
#define ICMP_HEADER_SIZE 8

/* Calculate ICMP checksum */
unsigned short checksum(void *b, int len) {
    unsigned short *buf = b;
    unsigned int sum = 0;
    unsigned short result;

    for (sum = 0; len > 1; len -= 2) {
        sum += *buf++;
    }
    if (len == 1) {
        sum += (*(unsigned char *)buf) << 8;
    }
    sum = (sum >> 16) + (sum & 0xFFFF);
    sum += (sum >> 16);
    result = ~sum;
    return result;
}

enum backend { RAW_ICMP, LINUX_PING, DARWIN_PING };

static int open_icmp(enum backend *mode) {
    *mode = RAW_ICMP;
#if defined(__linux__) || defined(__APPLE__)
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP);
    if (fd >= 0) {
#ifdef __linux__
        *mode = LINUX_PING;
        int enabled = 1;
        if (setsockopt(fd, IPPROTO_IP, IP_RECVTTL, &enabled, sizeof(enabled)) < 0) {
            perror("Error: IP_RECVTTL");
            close(fd);
            return -1;
        }
#else
        *mode = DARWIN_PING;
#endif
        return fd;
    }
    int reason = errno;
    if (reason != EPERM && reason != EACCES && reason != EPROTONOSUPPORT &&
        reason != ESOCKTNOSUPPORT && reason != EOPNOTSUPP && reason != EPROTOTYPE) {
        perror("Error: cannot create ICMP datagram socket");
        return -1;
    }
#endif
    int raw = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    if (raw < 0) {
        int error = errno;
#if defined(__linux__) || defined(__APPLE__)
        fprintf(stderr, "Error: ICMP datagram socket: %s\n", strerror(reason));
#endif
        fprintf(stderr, "Error: cannot create raw socket: %s\n", strerror(error));
#ifdef __linux__
        fprintf(stderr, "Check net.ipv4.ping_group_range and group membership. "
                        "Optional raw fallback: make setcap (cap_net_raw on helper only).\n");
#else
        fprintf(stderr, "Check ICMP socket support and permissions on this system.\n");
#endif
    }
    return raw;
}

/* Darwin datagrams retain the IPv4 header. Linux ping sockets start at ICMP. */
static int reply_matches(const unsigned char *buf, size_t len, enum backend mode,
                         unsigned short id, unsigned short seq, int *ttl) {
    size_t offset = 0;
    if (mode != LINUX_PING) {
        if (len < 20 || buf[0] >> 4 != 4 || buf[9] != IPPROTO_ICMP)
            return 0;
        offset = (buf[0] & 15) * 4;
        if (offset < 20)
            return 0;
        *ttl = buf[8];
    }
    if (len < offset + ICMP_HEADER_SIZE)
        return 0;
    const unsigned char *icmp = buf + offset;
    return icmp[0] == ICMP_ECHOREPLY && icmp[1] == 0 &&
           ((icmp[4] << 8) | icmp[5]) == id &&
           ((icmp[6] << 8) | icmp[7]) == seq;
}

#ifdef __linux__
static int control_ttl(struct msghdr *msg) {
    if (msg->msg_flags & MSG_CTRUNC)
        return -1;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(msg); c; c = CMSG_NXTHDR(msg, c)) {
        if (c->cmsg_level == IPPROTO_IP && c->cmsg_type == IP_TTL &&
            c->cmsg_len >= CMSG_LEN(sizeof(int))) {
            int ttl;
            memcpy(&ttl, CMSG_DATA(c), sizeof(ttl));
            return ttl;
        }
    }
    return -1;
}
#endif

int main(int argc, char *argv[]) {
    if (argc < 3 || argc > 4) {
        fprintf(stderr, "Usage: %s <host> <timeout_ms> [icmp_seq]\n", argv[0]);
        return 1;
    }

    const char *host = argv[1];
    const char *timeout_arg = argv[2];
    char *endptr = NULL;
    errno = 0;
    long timeout_value = strtol(timeout_arg, &endptr, 10);
    if (endptr == timeout_arg || *endptr != '\0') {
        fprintf(stderr, "Error: timeout_ms must be an integer value\n");
        return 2;
    }
    if (errno == ERANGE) {
        fprintf(stderr, "Error: timeout_ms is out of range\n");
        return 2;
    }
    if (timeout_value <= 0) {
        fprintf(stderr, "Error: timeout_ms must be positive\n");
        return 2;
    }
    if (timeout_value > 60000) {
        fprintf(stderr, "Error: timeout_ms must be 60000ms or less\n");
        return 2;
    }
    int timeout_ms = (int)timeout_value;

    /* Parse optional icmp_seq argument (default: 1) */
    unsigned short icmp_seq_value = 1;
    if (argc == 4) {
        const char *seq_arg = argv[3];
        char *seq_endptr = NULL;
        errno = 0;
        long seq_long = strtol(seq_arg, &seq_endptr, 10);
        if (seq_endptr == seq_arg || *seq_endptr != '\0') {
            fprintf(stderr, "Error: icmp_seq must be an integer\n");
            return 2;
        }
        if (errno == ERANGE || seq_long < 0 || seq_long > 65535) {
            fprintf(stderr, "Error: icmp_seq must be between 0 and 65535\n");
            return 2;
        }
        icmp_seq_value = (unsigned short)seq_long;
    }

    /* Resolve hostname */
    struct addrinfo hints, *res;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    /* Resolver hints only. Some resolvers reject SOCK_DGRAM with ICMP. */
    hints.ai_socktype = SOCK_RAW;
    hints.ai_protocol = IPPROTO_ICMP;

    int status = getaddrinfo(host, NULL, &hints, &res);
    if (status != 0) {
        fprintf(stderr, "Error: cannot resolve host %s: %s\n", host, gai_strerror(status));
        return 3;
    }

    enum backend mode;
    int sockfd = open_icmp(&mode);
    if (sockfd < 0) {
        freeaddrinfo(res);
        return 4;
    }

    struct sockaddr_in *dest_addr = (struct sockaddr_in *)res->ai_addr;

    /* Connect socket to limit received packets to the target host */
    if (connect(sockfd, (struct sockaddr *)dest_addr, sizeof(*dest_addr)) < 0) {
        fprintf(stderr, "Error: connect failed: %s\n", strerror(errno));
        close(sockfd);
        freeaddrinfo(res);
        return 4;
    }

    /* Increase receive buffer to reduce drops under high ICMP volume */
    int rcvbuf_bytes = 256 * 1024;
    if (setsockopt(sockfd, SOL_SOCKET, SO_RCVBUF, &rcvbuf_bytes, sizeof(rcvbuf_bytes)) < 0) {
        fprintf(stderr, "Warning: setsockopt(SO_RCVBUF) failed: %s\n", strerror(errno));
    }

    /* Filter ICMP to only accept echo replies to reduce per-process load */
#ifdef ICMP_FILTER
    struct icmp_filter filter;
    filter.data = ~(1U << ICMP_ECHOREPLY);
    if (mode == RAW_ICMP && setsockopt(sockfd, SOL_RAW, ICMP_FILTER, &filter, sizeof(filter)) < 0) {
        fprintf(stderr, "Warning: setsockopt(ICMP_FILTER) failed: %s\n", strerror(errno));
    }
#endif

    unsigned short expected_id = getpid() & 0xFFFF;
    if (mode == LINUX_PING) {
        /* connect() auto-binds the ping socket. The port is its echo ID. */
        struct sockaddr_in local;
        socklen_t size = sizeof(local);
        if (getsockname(sockfd, (struct sockaddr *)&local, &size) < 0) {
            perror("Error: getsockname");
            close(sockfd);
            freeaddrinfo(res);
            return 4;
        }
        expected_id = ntohs(local.sin_port);
    }

    unsigned short packet[PACKET_SIZE / 2] = {0};
    packet[0] = htons(ICMP_ECHO << 8);
    packet[2] = htons(expected_id);
    packet[3] = htons(icmp_seq_value);
    if (mode != LINUX_PING)
        packet[1] = checksum(packet, PACKET_SIZE);

    /* Record start time */
    struct timeval start_time, end_time;
    gettimeofday(&start_time, NULL);

    /* Send ICMP echo request.
     * The socket is already connected above; use send() for portability.
     * On macOS, sendto() on a connected socket can fail with EISCONN.
     */
    ssize_t sent = send(sockfd, packet, PACKET_SIZE, 0);
    if (sent < 0) {
        fprintf(stderr, "Error: send failed: %s\n", strerror(errno));
        close(sockfd);
        freeaddrinfo(res);
        return 5;
    }

    /* Calculate absolute deadline for timeout */
    struct timeval deadline;
    deadline.tv_sec = start_time.tv_sec + (timeout_ms / 1000);
    deadline.tv_usec = start_time.tv_usec + ((timeout_ms % 1000) * 1000);
    if (deadline.tv_usec >= 1000000) {
        deadline.tv_sec += 1;
        deadline.tv_usec -= 1000000;
    }

    /* Expected values for matching reply */
    uint32_t expected_addr = dest_addr->sin_addr.s_addr;
    int reply_ttl = -1;

    /* Loop until we receive a matching reply or timeout */
    while (1) {
        /* Calculate remaining time until deadline */
        struct timeval now;
        gettimeofday(&now, NULL);

        struct timeval remaining;
        remaining.tv_sec = deadline.tv_sec - now.tv_sec;
        remaining.tv_usec = deadline.tv_usec - now.tv_usec;

        if (remaining.tv_usec < 0) {
            remaining.tv_sec -= 1;
            remaining.tv_usec += 1000000;
        }

        /* Check if timeout has already expired */
        if (remaining.tv_sec < 0 || (remaining.tv_sec == 0 && remaining.tv_usec <= 0)) {
            /* Timeout */
            close(sockfd);
            freeaddrinfo(res);
            return 7;
        }

        /* Wait for data with remaining timeout */
        fd_set read_fds;
        FD_ZERO(&read_fds);
        FD_SET(sockfd, &read_fds);

        int select_result = select(sockfd + 1, &read_fds, NULL, NULL, &remaining);
        if (select_result < 0) {
            fprintf(stderr, "Error: select failed: %s\n", strerror(errno));
            close(sockfd);
            freeaddrinfo(res);
            return 6;
        }

        if (select_result == 0) {
            /* Timeout */
            close(sockfd);
            freeaddrinfo(res);
            return 7;
        }

        unsigned char recv_buf[1024];
        struct sockaddr_in source = {0};
        struct iovec iov = { .iov_base = recv_buf, .iov_len = sizeof(recv_buf) };
        struct msghdr msg = {0};
        msg.msg_name = &source;
        msg.msg_namelen = sizeof(source);
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
#ifdef __linux__
        union {
            struct cmsghdr align;
            unsigned char bytes[CMSG_SPACE(sizeof(int))];
        } control;
        if (mode == LINUX_PING) {
            msg.msg_control = control.bytes;
            msg.msg_controllen = sizeof(control.bytes);
        }
#endif
        ssize_t received = recvmsg(sockfd, &msg, 0);
        if (received < 0) {
            perror("Error: recvmsg");
            close(sockfd);
            freeaddrinfo(res);
            return 8;
        }
        if ((msg.msg_flags & MSG_TRUNC) || source.sin_addr.s_addr != expected_addr ||
            !reply_matches(recv_buf, (size_t)received, mode, expected_id, icmp_seq_value, &reply_ttl))
            continue;
#ifdef __linux__
        if (mode == LINUX_PING) {
            reply_ttl = control_ttl(&msg);
            if (reply_ttl < 0 || reply_ttl > 255) {
                fprintf(stderr, "Error: missing or invalid IP_TTL control message\n");
                close(sockfd);
                freeaddrinfo(res);
                return 8;
            }
        }
#endif
        gettimeofday(&end_time, NULL);
        break;
    }

    /* Calculate RTT in milliseconds */
    double rtt_ms = (end_time.tv_sec - start_time.tv_sec) * 1000.0 +
                    (end_time.tv_usec - start_time.tv_usec) / 1000.0;

    /* Output result */
    printf("rtt_ms=%.3f ttl=%d\n", rtt_ms, reply_ttl);

    close(sockfd);
    freeaddrinfo(res);
    return 0;
}
