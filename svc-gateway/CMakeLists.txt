add_executable(svc_gateway
  src/main.c
)
target_link_libraries(svc_gateway PRIVATE vey::fw_net)
vey_apply_c_flags(svc_gateway)

if(VEY_C_TESTS)
  add_executable(test_svc_gateway tests/test_gateway.c)
  target_link_libraries(test_svc_gateway PRIVATE vey::fw_net)
  add_test(NAME test_svc_gateway COMMAND test_svc_gateway)
endif()
