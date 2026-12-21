e33_module(net STATIC
	SOURCES
		include/e33/net/address.hpp
		include/e33/net/discord.hpp
		include/e33/net/function_ref.hpp
		include/e33/net/hash.hpp
		include/e33/net/player_name.hpp
		include/e33/net/serialize.hpp
		include/e33/net/session.hpp
		include/e33/net/steam.hpp
		include/e33/net/transport.hpp
		address.cpp
		blob.hpp
		blob.cpp
		clock_sync.hpp
		clock_sync.cpp
		connection.hpp
		connection.cpp
		discord.cpp
		hash.cpp
		player_name.cpp
		protocol.hpp
		protocol.cpp
		public_ip.hpp
		public_ip.cpp
		service.cpp
		session_core.hpp
		session_core.cpp
		steam_api.hpp
		steam_api.cpp
		steam_dispatch.hpp
		steam_dispatch.cpp
		steam_transport.hpp
		steam_transport.cpp
		udp_transport.hpp
		udp_transport.cpp
	PUBLIC core)
target_link_libraries(e33_net PRIVATE ws2_32 iphlpapi bcrypt winhttp)
