#ifndef RESOURCE_H
#define RESOURCE_H

#define NUM_RESOURCES 10
#define NUM_INSTANCES 5
#define MAX_PROCESSES 18

typedef struct {
	int available[NUM_RESOURCES];
	int allocated[MAX_PROCESSES][NUM_RESOURCES];
	int request[MAX_PROCESSES][NUM_RESOURCES];

} ResourceTable;

#endif
