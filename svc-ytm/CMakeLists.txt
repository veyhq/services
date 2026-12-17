add_executable(svc_ytm
  src/main.c
)
target_link_libraries(svc_ytm PRIVATE yt::all vey::fw_net)
vey_apply_c_flags(svc_ytm)

if(VEY_C_TESTS)
  add_executable(test_svc_ytm tests/test_svc_ytm.c)
  target_link_libraries(test_svc_ytm PRIVATE yt::all vey::fw_net)
  add_test(NAME test_svc_ytm COMMAND test_svc_ytm)
endif()
