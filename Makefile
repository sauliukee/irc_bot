CC = gcc
CFLAGS = -Wall -Wextra -Werror -O2 -pthread -lrt
LDFLAGS = -lcurl -ljansson
TARGET = bot
SRC = bot.c

all: $(TARGET)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) -o $(TARGET) $(SRC) $(LDFLAGS)

run: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(TARGET)
