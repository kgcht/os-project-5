#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/msg.h>
#include "resource.h"
#include <string.h>

#define NANO_PER_SEC 1000000000

typedef struct {
	unsigned int seconds;
	unsigned int nanoseconds;
} SimClock;

typedef struct {
	long mtype;
	long mvalue;
} Message;

int main(int argc, char *argv[]) {
	if (argc < 4) {
		fprintf(stderr, "Usage: user_proc <sec> <nano> <ppid>\n");
		return 1;
	}

	int termSec = atoi(argv[1]);
	int termNano = atoi(argv[2]);
	pid_t myPpid = (pid_t)atoi(argv[3]);
	pid_t myPid = getpid();

	key_t shmKey = ftok("oss.c", 42);
	int shmId = shmget(shmKey, sizeof(SimClock), 0666);
	if (shmId < 0) { perror("user_proc shmget"); return 1; }
	SimClock *clk = (SimClock *)shmat(shmId, NULL, 0);
	if (clk == (void*)-1) { perror("user_proc shmat"); return 1; }

	key_t msgKey = ftok("oss.c", 99);
	int msgId = msgget(msgKey, 0666);
	if (msgId < 0) { perror("user_proc msgget"); return 1; }

	long targetSec = clk -> seconds + termSec;
	long targetNano = clk -> nanoseconds + termNano;
	if (targetNano >= NANO_PER_SEC) {
		targetSec++;
		targetNano -= NANO_PER_SEC;
	}

	int myResources[NUM_RESOURCES];
	memset(myResources, 0, sizeof(myResources));
	srand(myPid);

Message inMsg, outMsg;

	while (1) {
		if (msgrcv(msgId, &inMsg, sizeof(long), (long)myPid, 0) < 0) {
			perror("user_proc msgrcv");
			break;
		}

		if (clk -> seconds > targetSec || (clk -> seconds == targetSec && clk -> nanoseconds >= targetNano)) {
			printf("USER_PROC PID:%d terminating at %u:%u\n", myPid, clk -> seconds, clk -> nanoseconds);
			outMsg.mtype = (long)myPpid;
			outMsg.mvalue = 0;
			msgsnd(msgId, &outMsg, sizeof(long), 0);
			break;
		}

		int roll = rand() % 100;
		if (roll < 30) {
			int res = -1;
			for (int i = 0; i < NUM_RESOURCES; i++) {
				if (myResources[i] > 0) { res = i; break; }
			}
			if (res >= 0) {
				myResources[res]--;
				outMsg.mtype = (long)myPpid;
				outMsg.mvalue = -(res + 1);
				msgsnd(msgId, &outMsg, sizeof(long), 0);
			} else {
				int reqRes = rand() % NUM_RESOURCES;
				if (myResources[reqRes] < NUM_INSTANCES) {
					outMsg.mtype = (long)myPpid;
					outMsg.mvalue = reqRes + 1;
					msgsnd(msgId, &outMsg, sizeof(long), 0);
					myResources[reqRes]++;
				}
			}
		} else {
			int reqRes = rand() % NUM_RESOURCES;
			if (myResources[reqRes] < NUM_INSTANCES) {
				outMsg.mtype = (long)myPpid;
				outMsg.mvalue = reqRes + 1;
				msgsnd(msgId, &outMsg, sizeof(long), 0);
				myResources[reqRes]++;
			} else {
				outMsg.mtype = (long)myPpid;
				outMsg.mvalue = -(reqRes + 1);
				msgsnd(msgId, &outMsg, sizeof(long), 0);
				myResources[reqRes]--;
			}
		}
	}

	shmdt(clk);
	return 0;
}
