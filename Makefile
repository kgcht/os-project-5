CC = gcc
CFLAGS = -Wall -Wextra -g

all: oss user_proc

oss: oss.c
	$(CC) $(CFLAGS) -o oss oss.c

user_proc: user_proc.c
	$(CC) $(CFLAGS) -o user_proc user_proc.c

clean:
	rm -f oss user_proc *.o
