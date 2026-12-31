/*
 * One-click diagnostic report: versions, process names, a fixed list of settings files and the
 * tails of the logs, written as a single text file with secrets and addresses removed.
 * Nothing is uploaded; account files (Jellyfin, Kikoeru, Tailscale) are never opened.
 */
#pragma once
#include <stddef.h>
#include <time.h>

typedef struct {
    int secrets;   /* passwords, tokens and account names removed */
    int addresses; /* URLs, IP and MAC addresses removed */
} DiagStats;

/* Redacts one line (no newline) into out. Counts what was removed. */
void diag_redact(const char *in, char *out, size_t n, DiagStats *st);

/* sdroot is "/mnt/SDCARD" and sysroot "" on the device. Returns 0 and the report's path. */
int diag_export(const char *sdroot, const char *sysroot, time_t now,
                char *out_path, size_t path_n, DiagStats *st);
