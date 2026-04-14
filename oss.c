#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/msg.h>
#include <signal.h>
#include <time.h>
#include <errno.h>
#include <stdarg.h>
#include "resource.h"

#define NANO_PER_SEC 1000000000
#define HALF_SEC_NS 500000000
#define TEN_MS 10000000
#define ONE_SEC_NS 1000000000

typedef struct {
	unsigned int seconds;
	unsigned int nanoseconds;
} SimClock;

typedef struct {
	int occupied;
	pid_t pid;
	int startSeconds;
	int startNano;
	int blocked;
	int resourcesAllocated[NUM_RESOURCES];
	int requestedResource;
} PCB;

typedef struct {
	long mtype;
	long mvalue;
} Message;

static int shmId = -1;
static int msgId = -1;
static SimClock *clock_ptr = NULL;
static PCB processTable[MAX_PROCESSES];
static ResourceTable resTable;

static int totalLaunched = 0;
static int totalRequests = 0;
static int grantedImmediate = 0;
static int deadlockRuns = 0;
static int deadlockKills = 0;
static int logLines = 0;
static long lastTablePrint = 0;
static long lastDeadlock = 0;

static FILE *logFp = NULL;

void cleanup(void);
void signalHandler(int sig);
void initProcessTable(void);
void initResourceTable(void);
void printProcessTable(void);
void printResourceTable(void);
int findFreeSlot(void);
int countActiveChildren(void);
int findSlotByPid(pid_t pid);
void releaseAllResources(int slot);
int detectDeadlock(int *deadlocked, int *count);
void logAndPrint(const char *fmt, ...);

void logAndPrint(const char *fmt, ...) {
	if (logLines >= 10000) return;
	va_list args;
	va_start(args, fmt);
	vprintf(fmt, args);
	va_end(args);
	if (logFp) {
		va_start(args, fmt);
		vfprintf(logFp, fmt, args);
		va_end(args);
	}
	logLines++;
}

void cleanup(void) {
	for (int i = 0; i < MAX_PROCESSES; i++) {
		if (processTable[i].occupied) {
			kill(processTable[i].pid, SIGTERM);
		}
	}

	while (wait(NULL) > 0);
	if (clock_ptr) shmdt(clock_ptr);
	if (shmId != -1) shmctl(shmId, IPC_RMID, NULL);
	if (msgId != -1) msgctl(msgId, IPC_RMID, NULL);
	if (logFp) fclose(logFp);
}

void signalHandler(int sig) {
	(void)sig;
	logAndPrint("\nOSS: Signal received, cleaning up.\n");
	cleanup();
	exit(0);
}

void initProcessTable(void) {
	memset(processTable, 0, sizeof(processTable));
}

void initResourceTable(void) {
	for (int i = 0; i < NUM_RESOURCES; i++) {
		resTable.available[i] = NUM_INSTANCES;
		for (int j = 0; j < MAX_PROCESSES; j++) {
			resTable.allocated[j][i] = 0;
			resTable.request[j][i] = 0;
		}
	}
}

int findFreeSlot(void) {
	for (int i = 0; i < MAX_PROCESSES; i++)
		if (!processTable[i].occupied) return i;
	return -1;
}

int countActiveChildren(void) {
	int count = 0;
	for (int i = 0; i < MAX_PROCESSES; i++)
		if (processTable[i].occupied) count++;
	return count;
}

int findSlotByPid(pid_t pid) {
	for (int i = 0; i < MAX_PROCESSES; i++)
		if (processTable[i].occupied && processTable[i].pid == pid)
			return i;
	return -1;
}

void releaseAllResources(int slot) {
	for (int i = 0; i < NUM_RESOURCES; i++) {
		resTable.available[i] += resTable.allocated[slot][i];
		resTable.allocated[slot][i] = 0;
		resTable.request[slot][i] = 0;
	}
	processTable[slot].requestedResource = -1;
}

void printProcessTable(void) {
	logAndPrint("OSS PID:%d SysClockS: %u SysclockNano: %u\n", getpid(), clock_ptr -> seconds, clock_ptr -> nanoseconds);
	logAndPrint("Process Table:\n");
	logAndPrint("%-6s %-8s %-7s %-8s %-8s\n", "Entry", "Occupied", "PID", "StartS", "Blocked");
	for (int i = 0; i < MAX_PROCESSES; i++) {
		logAndPrint("%-6d %-8d %-7d %-8d %-8d\n",
				i,
				processTable[i].occupied,
				processTable[i].pid,
				processTable[i].startSeconds,
				processTable[i].blocked);
	}
}

void printResourceTable(void) {
	logAndPrint("Resources available:\n");
	logAndPrint("  ");
	for (int i = 0; i < NUM_RESOURCES; i++)
		logAndPrint("R%-3d", i);
	logAndPrint("\n  ");
	for (int i = 0; i < NUM_RESOURCES; i++)
		logAndPrint("%-4d", resTable.available[i]);
	logAndPrint("\n");
	logAndPrint("Resources allocated:\n");
	logAndPrint("  ");
	for (int i = 0; i < NUM_RESOURCES; i++)
		logAndPrint("R%-3d", i);
	logAndPrint("\n");
	for (int j = 0; j < MAX_PROCESSES; j++) {
		if (!processTable[j].occupied) continue;
		logAndPrint("P%-2d", j);
		for (int i = 0; i < NUM_RESOURCES; i++)
			logAndPrint("%-4d", resTable.allocated[j][i]);
		logAndPrint("\n");
	}
}

int detectDeadlock(int *deadlocked, int *count) {
	int work[NUM_RESOURCES];
	int finish[MAX_PROCESSES];
	*count = 0;

	for (int i = 0; i < NUM_RESOURCES; i++)
		work[i] = resTable.available[i];
	for (int i = 0; i < MAX_PROCESSES; i++)
		finish[i] = !processTable[i].occupied;

	int changed = 1;
	while (changed) {
		changed = 0;
		for (int i = 0; i < MAX_PROCESSES; i++) {
			if (finish[i]) continue;
			if (!processTable[i].blocked) {
				finish[i] = 1;
				changed = 1;
				for (int j = 0; j < NUM_RESOURCES; j++)
					work[j] += resTable.allocated[i][j];
				continue;
			}
			int res = processTable[i].requestedResource;
			if (res >= 0 && work[res] > 0) {
				finish[i] = 1;
				changed = 1;
				for (int j = 0; j < NUM_RESOURCES; j++)
					work[j] += resTable.allocated[i][j];
			}
		}
	}

	for (int i = 0; i < MAX_PROCESSES; i++) {
		if (!finish[i]) {
			deadlocked[(*count)++] = i;
		}
	}

	return *count > 0;
}

int main(int argc, char *argv[]) {
	int n = 5;
	int s = 3;
	float t = 5.0f;
	float i_interval = 1.0f;
	char logfile[256] = "oss.log";

	int opt;
	while ((opt = getopt(argc, argv, "hn:s:t:i:f:")) != -1) {
		switch (opt) {
			case 'h':
				printf("Usage: oss [-h] [-n proc] [-s simul] [-t timelimit] [-i interval] [-f logfile]\n");
				return 0;
			case 'n': n = atoi(optarg); break;
			case 's': s = atoi(optarg); break;
			case 't': t = atof(optarg); break;
			case 'i': i_interval = atof(optarg); break;
			case 'f': strncpy(logfile, optarg, sizeof(logfile)-1); break;
			default:
				  fprintf(stderr, "Unknown option. Use -h for help.\n");
				  return 1;
		}
	}

	logFp = fopen(logfile, "w");
	if (!logFp) { perror("fopen"); return 1; }

	signal(SIGINT, signalHandler);
	signal(SIGTERM, signalHandler);
	signal(SIGALRM, signalHandler);
	alarm(5);

key_t shmKey = ftok("oss.c", 42);
  shmId = shmget(shmKey, sizeof(SimClock), IPC_CREAT | 0666);
  if (shmId < 0) { perror("shmget"); cleanup(); return 1; }
  clock_ptr = (SimClock *) shmat(shmId, NULL, 0);
  if (clock_ptr == (void*)-1) { perror("shmat"); cleanup(); return 1; }
  clock_ptr -> seconds = 0;
  clock_ptr -> nanoseconds = 0;

  key_t msgKey = ftok("oss.c", 99);
  msgId = msgget(msgKey, IPC_CREAT | 0666);
  if (msgId < 0) { perror("msgget"); cleanup(); return 1; }

  initProcessTable();
  initResourceTable();
  srand(time(NULL));

  int launched = 0;
  long launchIntervalNs = (long)(i_interval * NANO_PER_SEC);
  long lastLaunchNs = -(launchIntervalNs + 1);

while (1) {
	int active = countActiveChildren();
	if (launched >= n && active == 0) break;

	long nowNs = (long)clock_ptr -> seconds * NANO_PER_SEC
		+ clock_ptr -> nanoseconds;

	if (launched < n && active < s &&
			(nowNs - lastLaunchNs) >= launchIntervalNs) {
		int slot = findFreeSlot();
		if (slot != -1) {
			int termSec = (rand() % (int)t) + 1;
			int termNano = rand() % NANO_PER_SEC;

			char secArg[32], nanoArg[32], ppidArg[32];
			snprintf(secArg, sizeof(secArg), "%d", termSec);
			snprintf(nanoArg, sizeof(nanoArg), "%d", termNano);
			snprintf(ppidArg, sizeof(ppidArg), "%d", getpid());

			pid_t pid = fork();
			if (pid < 0) { perror("fork"); cleanup(); return 1; }
			if (pid == 0) {
				execl("./user_proc", "user_proc", secArg, nanoArg, ppidArg, NULL);
				perror("execl");
				exit(1);
			}

			processTable[slot].occupied = 1;
			processTable[slot].pid = pid;
			processTable[slot].startSeconds = clock_ptr -> seconds;
			processTable[slot].startNano = clock_ptr -> nanoseconds;
			processTable[slot].blocked = 0;
			processTable[slot].requestedResource = -1;

			launched++;
			totalLaunched++;
			lastLaunchNs = nowNs;

			logAndPrint("OSS: Launching user_proc PID %d slot %d at time %u:%u\n", pid, slot, clock_ptr -> seconds, clock_ptr -> nanoseconds);
			printProcessTable();
		}
	}

	for (int i = 0; i < MAX_PROCESSES; i++) {
		if (!processTable[i].occupied) continue;
		if (!processTable[i].blocked) continue;
		int res = processTable[i].requestedResource;
		if (res >= 0 && resTable.available[res] > 0) {
			resTable.available[res]--;
			resTable.allocated[i][res]++;
			processTable[i].blocked = 0;
			processTable[i].requestedResource = -1;
			logAndPrint("OSS: Unblocking P%d granting R%d at time %u:%u\n", i, res, clock_ptr -> seconds, clock_ptr -> nanoseconds);
		}
	}

	clock_ptr -> nanoseconds += TEN_MS;
	if (clock_ptr -> nanoseconds >= NANO_PER_SEC) {
		clock_ptr -> seconds++;
		clock_ptr -> nanoseconds -= NANO_PER_SEC;
	}

	nowNs = (long)clock_ptr -> seconds * NANO_PER_SEC
		+ clock_ptr -> nanoseconds;

	int chosen = -1;
	for (int i = 0; i < MAX_PROCESSES; i++) {
		if (processTable[i].occupied && !processTable[i].blocked) {
			chosen = i;
			break;
		}
	}

	if (chosen != -1) {
		pid_t targetPid = processTable[chosen].pid;

		Message outMsg;
		outMsg.mtype = targetPid;
		outMsg.mvalue = 1;
		if (msgsnd(msgId, &outMsg, sizeof(long), 0) < 0)
			perror("msgsnd");

		Message inMsg;
		if (msgrcv(msgId, &inMsg, sizeof(long), (long)getpid(), 0) < 0) {
			if (errno != EINTR) perror("msgrcv");
		} else {
			long mval = inMsg.mvalue;
			totalRequests++;

			if (mval == 0) {
				logAndPrint("OSS: P%d PID %d terminating at time %u:%u\n", chosen, targetPid, clock_ptr -> seconds, clock_ptr -> nanoseconds);
				releaseAllResources(chosen);
				waitpid(targetPid, NULL, 0);
				memset(&processTable[chosen], 0, sizeof(PCB));

			} else if (mval > 0) {
				int res = (int)mval - 1;
				logAndPrint("OSS: P%d requesting R%d at time %u:%u\n", chosen, res, clock_ptr -> seconds, clock_ptr -> nanoseconds);
				if (resTable.available[res] > 0) {
					resTable.available[res]--;
					resTable.allocated[chosen][res]++;
					processTable[chosen].resourcesAllocated[res]++;
					grantedImmediate++;
					logAndPrint("OSS: Granting P%d R%d at time %u:%u\n", chosen, res, clock_ptr -> seconds, clock_ptr -> nanoseconds);
				} else {
					processTable[chosen].blocked = 1;
					processTable[chosen].requestedResource = res;
					resTable.request[chosen][res]++;
					logAndPrint("OSS: Blocking P%d waiting for R%d at time %u:%u\n", chosen, res, clock_ptr -> seconds, clock_ptr -> nanoseconds);
			}
		} else {
			int res = (int)(-mval) -1;
			if (resTable.allocated[chosen][res] > 0) {
				resTable.available[res]++;
				resTable.allocated[chosen][res]--;
				processTable[chosen].resourcesAllocated[res]--;
				logAndPrint("OSS: P%d releasing R%d at time %u:%u\n", chosen, res, clock_ptr -> seconds, clock_ptr -> nanoseconds);
			}
		}
	}
}

	if (nowNs - lastTablePrint >= HALF_SEC_NS) {
		printProcessTable();
		printResourceTable();
		lastTablePrint = nowNs;
	}

	if (nowNs - lastDeadlock >= ONE_SEC_NS) {
		int deadlocked[MAX_PROCESSES];
		int count = 0;
		deadlockRuns++;
		if (detectDeadlock(deadlocked, &count)) {
			logAndPrint("OSS: Deadlock detected at time %u:%u\n", clock_ptr -> seconds, clock_ptr -> nanoseconds);
			logAndPrint("OSS: Deadlocked processes: ");
			for (int i = 0; i < count; i++)
				logAndPrint("P%d ", deadlocked[i]);
			logAndPrint("\n");

			int victim = deadlocked[0];
			pid_t victimPid = processTable[victim].pid;
			logAndPrint("OSS: Killing P%d PID %d to resolve deadlock\n", victim, victimPid);
			releaseAllResources(victim);
			kill(victimPid, SIGTERM);
			waitpid(victimPid, NULL, 0);
			memset(&processTable[victim], 0, sizeof(PCB));
			deadlockKills++;
		}
		lastDeadlock = nowNs;
	}

	pid_t dead;
	while ((dead = waitpid(-1, NULL, WNOHANG)) > 0) {
		int dslot = findSlotByPid(dead);
		if (dslot != -1) {
			releaseAllResources(dslot);
			memset(&processTable[dslot], 0, sizeof(PCB));
		}
	}
}

	double pctGranted = 0.0;
	if (totalRequests > 0)
		pctGranted = 100.0 * grantedImmediate / totalRequests;

	logAndPrint("\n=== OSS Final Report ===\n");
	logAndPrint("Total processes launched : %d\n", totalLaunched);
	logAndPrint("Total resource requests : %d\n", totalRequests);
	logAndPrint("Granted immediately : %d (%.2f%%)\n", grantedImmediate, pctGranted);
	logAndPrint("Deadlock detection runs : %d\n", deadlockRuns);
	logAndPrint("Processes killed for deadlock: %d\n", deadlockKills);

	cleanup();
	return 0;
}
