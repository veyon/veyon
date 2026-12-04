include(BuildVeyonFuzzer)

# pre-auth path of the demo server (05-tls.md §10, threat model T-DEMO-05)
build_veyon_fuzzer(demoserverpreauth main.cpp ../../common/init.cpp ${CMAKE_SOURCE_DIR}/plugins/demo/DemoServerProtocol.cpp)
target_include_directories(demoserverpreauth PRIVATE ${CMAKE_SOURCE_DIR}/plugins/demo)
