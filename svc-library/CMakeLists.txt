add_executable(svc_library
  src/main.c
)
target_link_libraries(svc_library PRIVATE vey::fw_core vey::fw_net)
vey_apply_c_flags(svc_library)

if(VEY_C_TESTS)
  add_executable(test_svc_library tests/test_library.c)
  target_link_libraries(test_svc_library PRIVATE vey::fw_core vey::fw_net)
  add_test(NAME test_svc_library COMMAND test_svc_library)
endif()
