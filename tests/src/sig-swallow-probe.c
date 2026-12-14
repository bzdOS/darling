/* sig-swallow-probe.c - guest asks to die while a delivery is in flight.
 *
 * The SIGTRAP handler resets the disposition to SIG_DFL and re-raises the
 * signal from inside the handler (delivery depth > 0), exactly as a crash
 * handler does. The re-raise is SI_USER with the default disposition: the
 * explicit death request must be completed by the POST path, not swallowed.
 *
 * Pass:  the process dies of SIGTRAP (wrapper rc 133); the log has
 *        HANDLER-ENTERED and no MAIN-CONTINUED.
 * Fail:  the death is swallowed and the interrupted code runs on ->
 *        MAIN-CONTINUED, exit 3.
 */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void handler(int sig, siginfo_t *info, void *uctx)
{
	(void)sig; (void)info; (void)uctx;
	static const char entered[] = "HANDLER-ENTERED\n";
	(void)!write(1, entered, sizeof(entered) - 1);
	struct sigaction dfl;
	memset(&dfl, 0, sizeof(dfl));
	dfl.sa_handler = SIG_DFL;
	sigemptyset(&dfl.sa_mask);
	if (sigaction(SIGTRAP, &dfl, NULL) != 0) {
		static const char fail[] = "RESET-FAILED\n";
		(void)!write(1, fail, sizeof(fail) - 1);
		_exit(4);
	}
	kill(getpid(), SIGTRAP);
	static const char returning[] = "HANDLER-RETURNING\n";
	(void)!write(1, returning, sizeof(returning) - 1);
}

int main(void)
{
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = handler;
	sa.sa_flags = SA_SIGINFO;
	sigemptyset(&sa.sa_mask);
	if (sigaction(SIGTRAP, &sa, NULL) != 0) {
		perror("sigaction");
		return 2;
	}
	kill(getpid(), SIGTRAP);
	static const char continued[] = "MAIN-CONTINUED\n";
	(void)!write(1, continued, sizeof(continued) - 1);
	return 3;
}
