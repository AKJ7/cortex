add_executable(cx_unit_tests
    unit/main.cpp
    unit/test_accounts.cpp
    unit/test_agent.cpp
    unit/test_archive.cpp
    unit/test_args.cpp
    unit/test_artifact_store.cpp
    unit/test_cache.cpp
    unit/test_cfg.cpp
    unit/test_check.cpp
    unit/test_cmake_gen.cpp
    unit/test_cmake_provider.cpp
    unit/test_compile_commands.cpp
    unit/test_completions.cpp
    unit/test_credential.cpp
    unit/test_discover.cpp
    unit/test_audit.cpp
    unit/test_bench.cpp
    unit/test_conan_xmake.cpp
    unit/test_config.cpp
    unit/test_coverage.cpp
    unit/test_diagnostic.cpp
    unit/test_diff.cpp
    unit/test_dist.cpp
    unit/test_exclude_newer.cpp
    unit/test_doc.cpp
    unit/test_external.cpp
    unit/test_firmware.cpp
    unit/test_foreign.cpp
    unit/test_fuzz_corpus.cpp
    unit/test_gpu.cpp
    unit/test_hygiene.cpp
    unit/test_inspect.cpp
    unit/test_importer.cpp
    unit/test_index_check.cpp
    unit/test_index_tools.cpp
    unit/test_install.cpp
    unit/test_layout.cpp
    unit/test_limits.cpp
    unit/test_links.cpp
    unit/test_lints.cpp
    unit/test_lock.cpp
    unit/test_lockfile.cpp
    unit/test_manifest.cpp
    unit/test_manifest_edit.cpp
    unit/test_manpages.cpp
    unit/test_markup.cpp
    unit/test_mcp.cpp
    unit/test_mirror.cpp
    unit/test_number.cpp
    unit/test_pkg_config.cpp
    unit/test_policy.cpp
    unit/test_prebuilt.cpp
    unit/test_revisions.cpp
    unit/test_process.cpp
    unit/test_msvc.cpp
    unit/test_ninja_gen.cpp
    unit/test_build_plan.cpp
    unit/test_build_script.cpp
    unit/test_cmake_external.cpp
    unit/test_output.cpp
    unit/test_owners.cpp
    unit/test_profile.cpp
    unit/test_provision.cpp
    unit/test_self_update.cpp
    unit/test_publish.cpp
    unit/test_sbom.cpp
    unit/test_semver.cpp
    unit/test_semver_check.cpp
    unit/test_reproducible.cpp
    unit/test_scopes.cpp
    unit/test_script.cpp
    unit/test_server.cpp
    unit/test_registry_service.cpp
    unit/test_s3_storage.cpp
    unit/test_std_module.cpp
    unit/test_signing.cpp
    unit/test_solver.cpp
    unit/test_source_scan.cpp
    unit/test_timings.cpp
    unit/test_toml.cpp
    unit/test_target_preset.cpp
    unit/test_template.cpp
    unit/test_test_runner.cpp
    unit/test_toolchain.cpp
    unit/test_trusted_publishing.cpp
    unit/test_tools.cpp
    unit/test_tree.cpp
    unit/test_upgrade.cpp
    unit/test_version_set.cpp
    unit/test_visibility.cpp
    unit/test_watch.cpp
    unit/test_why_settings.cpp
    unit/test_workspace.cpp
    unit/test_xz.cpp
)
target_link_libraries(cx_unit_tests PRIVATE cx_core)
# The same warnings as cx_core (and as `cx build` of cortex gives its tests).
if(MSVC)
    target_compile_options(cx_unit_tests PRIVATE /W4)
else()
    target_compile_options(cx_unit_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion)
endif()
add_test(NAME unit COMMAND cx_unit_tests)

# End-to-end: drives the real `cx` binary through new/build/run/test/add with
# path and git dependencies. Needs cmake, git and a C/C++ compiler.
find_program(CX_BASH bash)
if(CX_BASH)
    add_test(NAME e2e COMMAND "${CX_BASH}" "${CMAKE_CURRENT_SOURCE_DIR}/e2e.sh" "$<TARGET_FILE:cx>")
    set_tests_properties(e2e PROPERTIES TIMEOUT 600)
endif()
