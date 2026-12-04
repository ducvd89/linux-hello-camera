#include <errno.h>
#include <fcntl.h>
#include <security/pam_appl.h>
#include <security/pam_ext.h>
#include <security/pam_modules.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <string.h>
#include <unistd.h>

// <libdir>/linux-hello-camera/linux-hello-camera-helper, i.e. /usr/lib/... for a /usr prefix.
static const char* const kHelperPath = LHC_HELPER_PATH;

// Shows one line from the helper's report pipe ("finger_ready [face]", "finger_retry N",
// "finger_failed") as a PAM info message: sudo prints it, the lock screen and the admin prompt
// show it under the password box.
static void showReport(pam_handle_t* pamh, int flags, const char* line) {
  if (flags & PAM_SILENT) {
    return;
  }
  int left = 0;
  if (strcmp(line, "finger_ready") == 0) {
    pam_info(pamh, "Touch the fingerprint reader.");
  } else if (strcmp(line, "finger_ready face") == 0) {
    pam_info(pamh, "Look at the camera or touch the fingerprint reader.");
  } else if (sscanf(line, "finger_retry %d", &left) == 1) {
    if (left == 1) {
      pam_info(pamh, "Fingerprint not recognised. Try again (1 try left).");
    } else {
      pam_info(pamh, "Fingerprint not recognised. Try again (%d tries left).", left);
    }
  } else if (strcmp(line, "finger_failed") == 0) {
    pam_info(pamh, "Fingerprint not recognised.");
  }
}

// Reads the report pipe until the helper closes it, showing each whole line.
static void relayReports(pam_handle_t* pamh, int flags, int fd) {
  char buffer[256];
  size_t used = 0;
  for (;;) {
    const ssize_t n = read(fd, buffer + used, sizeof(buffer) - 1 - used);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      return;
    }
    used += (size_t)n;
    buffer[used] = '\0';
    char* start = buffer;
    char* eol;
    while ((eol = strchr(start, '\n')) != nullptr) {
      *eol = '\0';
      showReport(pamh, flags, start);
      start = eol + 1;
    }
    used = strlen(start);
    memmove(buffer, start, used);
    if (used == sizeof(buffer) - 1) {
      used = 0;  // an overlong line: drop it
    }
  }
}

// Called by PAM when a user needs to be authenticated
PAM_EXTERN int pam_sm_authenticate(pam_handle_t* pamh, int flags, int argc, const char** argv) {
  // "lock_screen": the Plasma lock screen's background check (kde-fingerprint), see the helper.
  int lock_screen = 0;
  for (int i = 0; i < argc; ++i) {
    if (strcmp(argv[i], "lock_screen") == 0) {
      lock_screen = 1;
    }
  }

  int retval;

  const char* service = nullptr;
  retval = pam_get_item(pamh, PAM_SERVICE, (const void**)&service);
  if (retval != PAM_SUCCESS) {
    service = nullptr;
  }

  // A remote login (PAM_RHOST set, e.g. by sshd) must never be unlocked by the local camera.
  const char* rhost = nullptr;
  const bool remote = pam_get_item(pamh, PAM_RHOST, (const void**)&rhost) == PAM_SUCCESS &&
                      rhost != nullptr && rhost[0] != '\0';

  const char* pUsername;
  retval = pam_get_user(pamh, &pUsername, NULL);
  if (retval != PAM_SUCCESS) {
    return retval;
  }

  // A pipe for what the helper wants shown (fingerprint misses); its stdout/stderr can't be used.
  // The write end must not land on 0-2, which the helper points at /dev/null.
  int report[2] = {-1, -1};
  char report_arg[16] = "";
  if (pipe2(report, O_CLOEXEC) == 0) {
    if (report[1] <= STDERR_FILENO) {
      const int moved = fcntl(report[1], F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
      close(report[1]);
      report[1] = moved;
    }
    if (report[1] >= 0) {
      snprintf(report_arg, sizeof(report_arg), "%d", report[1]);
    } else {
      close(report[0]);
      report[0] = -1;
    }
  }

  pid_t pid = fork();
  if (pid < 0) {
    if (report[0] >= 0) {
      close(report[0]);
      close(report[1]);
    }
    return PAM_AUTH_ERR;
  } else if (pid == 0) {
    // Run "linux-hello-camera-helper auth --username <username> [--service <name>] [--remote]
    //      [--report-fd <fd>]"
    if (report[0] >= 0) {
      fcntl(report[1], F_SETFD, 0);  // keep the write end across exec
    }
    const char* args[12];
    int n = 0;
    args[n++] = "linux-hello-camera-helper";
    args[n++] = "auth";
    args[n++] = "--username";
    args[n++] = pUsername;
    if (service != nullptr && service[0] != '\0') {
      args[n++] = "--service";
      args[n++] = service;
    }
    if (remote) {
      args[n++] = "--remote";
    }
    if (lock_screen) {
      args[n++] = "--lock-screen";
    }
    if (report_arg[0] != '\0') {
      args[n++] = "--report-fd";
      args[n++] = report_arg;
    }
    args[n] = nullptr;
    execv(kHelperPath, const_cast<char* const*>(args));

    // If execl returns, it failed. Don't perror() here: this process's
    // stdio is inherited from the PAM caller (e.g. polkit-agent-helper-1),
    // which some callers (GNOME Shell's polkit agent) parse as a strict
    // line protocol -- any unexpected line on it derails the caller's
    // authentication state machine instead of a clean failure.
    exit(1);
  } else {
    if (report[0] >= 0) {
      close(report[1]);
      relayReports(pamh, flags, report[0]);  // until the helper exits
      close(report[0]);
    }
    int status;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }

    if (WIFEXITED(status)) {
      int exit_code = WEXITSTATUS(status);
      if (exit_code == 0) {
        return PAM_SUCCESS;
      } else if (exit_code == 2) {
        return PAM_IGNORE;
      } else {
        return PAM_AUTH_ERR;
      }
    } else {
      // Child did not exit normally (e.g., killed by signal)
      return PAM_AUTH_ERR;
    }
  }
}

// The functions below are required by PAM, but not needed in this module
PAM_EXTERN int pam_sm_open_session(pam_handle_t* pamh, int flags, int argc, const char** argv) {
  (void)pamh;
  (void)flags;
  (void)argc;
  (void)argv;
  return PAM_IGNORE;
}

PAM_EXTERN int pam_sm_acct_mgmt(pam_handle_t* pamh, int flags, int argc, const char** argv) {
  (void)pamh;
  (void)flags;
  (void)argc;
  (void)argv;
  return PAM_IGNORE;
}

PAM_EXTERN int pam_sm_close_session(pam_handle_t* pamh, int flags, int argc, const char** argv) {
  (void)pamh;
  (void)flags;
  (void)argc;
  (void)argv;
  return PAM_IGNORE;
}

PAM_EXTERN int pam_sm_chauthtok(pam_handle_t* pamh, int flags, int argc, const char** argv) {
  (void)pamh;
  (void)flags;
  (void)argc;
  (void)argv;
  return PAM_IGNORE;
}

PAM_EXTERN int pam_sm_setcred(pam_handle_t* pamh, int flags, int argc, const char** argv) {
  (void)pamh;
  (void)flags;
  (void)argc;
  (void)argv;
  return PAM_IGNORE;
}
