include(BuildVeyonFuzzer)

# an allowed consumer of veyon-pki-authority (capability boundary check in the top-level CMakeLists.txt)
build_veyon_fuzzer(pkiissuelog main.cpp)
target_link_libraries(pkiissuelog veyon-pki-authority)
