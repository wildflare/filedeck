CC = gcc
CFLAGS = -Wall -Wextra -std=c11
LIBS = -lncursesw

TARGET = fd
SRC = main.c

all: $(TARGET)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) $(SRC) -o $(TARGET) $(LIBS)

clean:
	rm -f $(TARGET)

.PHONY: all clean
