add_library(Multiplayer
"client.cpp"
"server.cpp"
"transfer_rules.cpp"
"raknet_stub.cpp"
)
target_include_directories(Multiplayer PUBLIC
${CMAKE_CURRENT_SOURCE_DIR}
"raknet"
)
