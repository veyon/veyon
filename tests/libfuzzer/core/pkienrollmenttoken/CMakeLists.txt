include(BuildVeyonFuzzer)

# an allowed consumer of veyon-pki-authority (capability boundary check in the top-level CMakeLists.txt)
build_veyon_fuzzer(pkienrollmenttoken main.cpp)
target_link_libraries(pkienrollmenttoken veyon-pki-authority)
