/* ---- DRM lease：出租副屏 + 强制收回 ---- */
static void *lease_server(void *arg) {
    (void)arg;
    const char *path = "/opt/panel/lease.sock";
    unlink(path);
    int srv = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    if (srv < 0) { shim_log("lease socket fail errno=%d", errno); return NULL; }
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa)); sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, path, sizeof(sa.sun_path) - 1);
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        shim_log("lease bind fail errno=%d", errno); close(srv); return NULL;
    }
    chmod(path, 0666);
    if (listen(srv, 4) < 0) { shim_log("lease listen fail errno=%d", errno); close(srv); return NULL; }
    shim_log("lease server on %s", path);
    int conn = -1;
    for (;;) {
        struct pollfd pf[2];
        pf[0].fd = srv; pf[0].events = POLLIN; pf[0].revents = 0;
        pf[1].fd = conn; pf[1].events = POLLIN; pf[1].revents = 0;
        int pr = poll(pf, conn >= 0 ? 2 : 1, 200);
        if (pr < 0) { if (errno == EINTR) continue; usleep(100000); continue; }
        if (conn >= 0 && pf[1].revents) {
            char buf[64];
            ssize_t n = recv(conn, buf, sizeof(buf) - 1, MSG_DONTWAIT);
            if (n <= 0) {
                int rrc = drmModeSetCrtc(g_master_fd, g_crtc_id, g_fbids[0], 0, 0, &g_conn_id, 1, &g_mode);
                shim_log("lease client gone, reclaim setcrtc rc=%d errno=%d", rrc, errno);
                g_lease_active = 0;
                close(conn); conn = -1;
            }
        }
        if (pf[0].revents & POLLIN) {
            int c = accept(srv, NULL, NULL);
            if (c < 0) continue;
            struct timeval tv; tv.tv_sec = 1; tv.tv_usec = 0;
            setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            char cmd[32]; memset(cmd, 0, sizeof(cmd));
            ssize_t cn = recv(c, cmd, sizeof(cmd) - 1, 0);
            if (cn > 0 && strncmp(cmd, "REVOKE", 6) == 0) {
                int rrc = drmModeRevokeLease(g_master_fd, g_lessee_id);
                shim_log("revoke lease id=%u rc=%d errno=%d", g_lessee_id, rrc, errno);
                int src = drmModeSetCrtc(g_master_fd, g_crtc_id, g_fbids[0], 0, 0, &g_conn_id, 1, &g_mode);
                shim_log("revoked, reclaim setcrtc rc=%d", src);
                if (conn >= 0) { close(conn); conn = -1; }
                g_lease_active = 0;
                ssize_t w = write(c, "OK\n", 3); (void)w;
                close(c);
                continue;
            }
            if (conn >= 0) { ssize_t w = write(c, "BUSY\n", 5); (void)w; close(c); continue; }
            g_lessee_id = 0;
            g_lease_active = 1;
            usleep(200000);
            uint32_t objs[3];
            objs[0] = g_crtc_id; objs[1] = g_conn_id; objs[2] = g_plane;
            struct drm_mode_create_lease cl;
            memset(&cl, 0, sizeof(cl));
            cl.object_ids = (uint64_t)(uintptr_t)objs;
            cl.object_count = 3;
            cl.flags = 0;
            int rc = ioctl(g_master_fd, DRM_IOCTL_MODE_CREATE_LEASE, &cl);
            shim_log("create_lease rc=%d errno=%d lessee=%u fd=%u", rc, errno, cl.lessee_id, cl.fd);
            if (rc < 0) { close(c); g_lease_active = 0; continue; }
            uint32_t hdr[4];
            hdr[0] = g_conn_id; hdr[1] = g_crtc_id; hdr[2] = g_plane; hdr[3] = cl.lessee_id;
            int lease_fd = (int)cl.fd;
            struct msghdr msg; memset(&msg, 0, sizeof(msg));
            char cbuf[CMSG_SPACE(sizeof(int))]; memset(cbuf, 0, sizeof(cbuf));
            struct iovec io = { .iov_base = hdr, .iov_len = sizeof(hdr) };
            msg.msg_iov = &io; msg.msg_iovlen = 1;
            msg.msg_control = cbuf; msg.msg_controllen = sizeof(cbuf);
            struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
            cm->cmsg_level = SOL_SOCKET; cm->cmsg_type = SCM_RIGHTS;
            cm->cmsg_len = CMSG_LEN(sizeof(int));
            memcpy(CMSG_DATA(cm), &lease_fd, sizeof(int));
            ssize_t n = sendmsg(c, &msg, 0);
            g_lessee_id = cl.lessee_id;
            shim_log("lease sent n=%zd lease_fd=%d", n, lease_fd);
            close(lease_fd);
            conn = c;
        }
    }
    return NULL;
}

