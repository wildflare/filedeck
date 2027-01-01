CC = gcc
CFLAGS = -Wall -Wextra -std=c11
LIBS = -lncursesw -lm

TARGET = fd
OBJS = main.o picture.o

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) $(OBJS) -o $(TARGET) $(LIBS)

main.o: main.c picture.h
	$(CC) $(CFLAGS) -c main.c -o main.o

# 画像を読んで縮める計算は、最適化しないと何倍も遅い
picture.o: picture.c picture.h stb_image.h
	$(CC) $(CFLAGS) -O2 -c picture.c -o picture.o

clean:
	rm -f $(TARGET) $(OBJS)

.PHONY: all clean
