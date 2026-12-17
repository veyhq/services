add_executable(svc_lyrics
  src/main.c
)
target_link_libraries(svc_lyrics PRIVATE lrc::pipeline vey::fw_net)
vey_apply_c_flags(svc_lyrics)

if(VEY_C_TESTS)
  add_executable(test_svc_lyrics tests/test_svc_lyrics.c)
  target_link_libraries(test_svc_lyrics PRIVATE lrc::pipeline vey::fw_net)
  add_test(NAME test_svc_lyrics COMMAND test_svc_lyrics)
endif()
