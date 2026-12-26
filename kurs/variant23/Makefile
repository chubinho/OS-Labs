.PHONY: all clean chat-server chat-client

all: chat-server chat-client

chat-server chat-client:
	$(MAKE) -C .. $@
	cp ../$@ $@

clean:
	rm -f chat-server chat-client
	$(MAKE) -C .. clean
