add_executable(FoliaCompletionTests
    ${FOLIA_SOURCE_ROOT}/tests/main.cpp
    ${FOLIA_SOURCE_ROOT}/tests/completion/completion.cpp
    ${FOLIA_SOURCE_ROOT}/tests/completion/edit.cpp
    ${FOLIA_SOURCE_ROOT}/tests/completion/protocol.cpp
    ${FOLIA_SOURCE_ROOT}/tests/completion/agent.cpp
    ${FOLIA_SOURCE_ROOT}/tests/completion/document_edit.cpp)
target_compile_features(FoliaCompletionTests PRIVATE cxx_std_23)
set_target_properties(FoliaCompletionTests PROPERTIES CXX_MODULE_STD ON)
target_include_directories(FoliaCompletionTests PRIVATE ${FOLIA_SOURCE_ROOT}/tests)
target_link_libraries(FoliaCompletionTests PRIVATE folia::ai Boost::ut_module)
add_test(NAME FoliaCompletionTests COMMAND FoliaCompletionTests)
set_tests_properties(FoliaCompletionTests PROPERTIES LABELS "completion;portable")
