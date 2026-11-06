import socket
import sys

PORT = 18194


def main():
	log = open(sys.argv[1], 'a', encoding='utf-8') if len(sys.argv) > 1 else None
	sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
	sock.bind(('0.0.0.0', PORT))
	print('listening on UDP 0.0.0.0:%d' % PORT, flush=True)
	try:
		while True:
			data, _ = sock.recvfrom(65535)
			text = data.decode('utf-8', errors='replace')
			print(text, end='', flush=True)
			if log:
				log.write(text)
				log.flush()
	except KeyboardInterrupt:
		pass
	finally:
		sock.close()
		if log:
			log.close()


if __name__ == '__main__':
	main()
