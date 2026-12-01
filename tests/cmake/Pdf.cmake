add_executable(FoliaPdfTests "${FOLIA_SOURCE_ROOT}/tests/main.cpp"
    "${FOLIA_SOURCE_ROOT}/tests/pdf/test_writer.cpp")
folia_test_defaults(FoliaPdfTests)
target_link_libraries(FoliaPdfTests PRIVATE folia::pdf Boost::ut_module)
add_test(NAME FoliaPdfTests COMMAND FoliaPdfTests)
set_tests_properties(FoliaPdfTests PROPERTIES LABELS "pdf;portable")
