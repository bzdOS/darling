// What the client half of rpc-reply-model-check asks of the server half.

// how long either half waits for the other: nothing waits this long unless a case fails, even on a loaded host
#define MODEL_PATIENCE 15
#ifdef __cplusplus
extern "C" {
#endif

// receive and run the calls that arrive on the bound datagram socket, as one guest thread's
void model_server_start(int socket);
// the client sent one more datagram
void model_server_sent(void);
// wait until the server has dealt with everything sent so far; 0 if it did not within MODEL_PATIENCE seconds
int model_server_settle(void);
// leave the next thread_self_trap unanswered
void model_server_hold_trap(void);
// answer the unanswered one now, the way the server routes a call's reply
void model_server_answer_trap(void);
// send its reply at once, past the interrupt levels: what a server that failed to hold it back would do
void model_server_leak_trap(void);
// the next handler or interrupt_suspend parks until a reply is pushed, as for a suspended thread
void model_server_park_next_exit(void);
// answer the unanswered thread_self_trap while the next interrupt_suspend holds the thread
void model_server_answer_trap_in_suspend(void);
// the same, but send the reply past the interrupt levels
void model_server_leak_trap_in_suspend(void);
// wait until that call is parked; 0 if it did not park within MODEL_PATIENCE seconds
int model_server_wait_parked(void);
// whether such a parked call saw the reply arrive (0 if it timed out or nothing parked)
int model_server_parked_until_push(void);
// the next interrupt_enter is the one of the suspend signal: the exit which ends it parks, and resumes at once
void model_server_suspend_next_enter(void);
// how many calls parked for a suspended thread
int model_server_parks(void);
// interrupt records and duct-taped signal states the server still holds
int model_server_records(void);
int model_server_states(void);
// errors and warnings the server code logged
const char* model_server_log(void);

#ifdef __cplusplus
}
#endif
