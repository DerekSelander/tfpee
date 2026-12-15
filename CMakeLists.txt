cmake_minimum_required(VERSION 3.16)
project(tfpeed C)

set(CMAKE_C_STANDARD 11)

set(LABEL       "com.tfpee")
set(PLIST       "${CMAKE_CURRENT_BINARY_DIR}/${LABEL}.plist")
set(INSTALL_BIN "/usr/local/libexec/tfpeed")
set(INSTALL_PLIST "/Library/LaunchDaemons/${LABEL}.plist")
set(ENTITLEMENTS "${CMAKE_CURRENT_SOURCE_DIR}/tfpeed.entitlements")

# bake env vars into the launchd plist. TFPEE_PROTECT makes the self-protection
# path available (still armed via com.tfpee.protect); TFPEE_KILL makes the
# kill-on-touch toggle available (still armed via com.tfpee.kill).
option(TFPEE_PROTECT "set TFPEE_PROTECT=1 in the launchd plist" OFF)
option(TFPEE_KILL "set TFPEE_KILL=1 in the launchd plist" OFF)

add_executable(tfpeed tfpeed.c)
add_executable(tfpee_client tfpee_client.c)

# daemon needs ES + libbsm on top of CF; client just CF
target_link_libraries(tfpeed "-framework CoreFoundation" "-lEndpointSecurity" "-lbsm")
target_link_libraries(tfpee_client "-framework CoreFoundation")

# make sign : ad-hoc sign with the ES entitlement. deliberately NOT a dep of
# build or install; run it yourself when you actually want protection.
#   cmake --build build && cmake --build build --target sign && sudo ... install
add_custom_target(sign
    COMMAND codesign --force --sign - --entitlements "${ENTITLEMENTS}" "$<TARGET_FILE:tfpeed>"
    DEPENDS tfpeed
    COMMENT "ad-hoc signing tfpeed with ES entitlements")

set(ENV_ENTRIES "")
if(TFPEE_PROTECT)
    string(APPEND ENV_ENTRIES "<key>TFPEE_PROTECT</key><string>1</string>")
endif()
if(TFPEE_KILL)
    string(APPEND ENV_ENTRIES "<key>TFPEE_KILL</key><string>1</string>")
endif()
if(ENV_ENTRIES)
    set(ENV_BLOCK "  <key>EnvironmentVariables</key><dict>${ENV_ENTRIES}</dict>\n")
else()
    set(ENV_BLOCK "")
endif()

# the launchd plist, points at where install() drops the binary
file(GENERATE OUTPUT "${PLIST}" CONTENT
"<?xml version=\"1.0\" encoding=\"UTF-8\"?>
<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">
<plist version=\"1.0\">
<dict>
  <key>Label</key><string>${LABEL}</string>
  <key>ProgramArguments</key><array><string>${INSTALL_BIN}</string></array>
  <key>MachServices</key><dict><key>${LABEL}</key><true/></dict>
  <key>KeepAlive</key><true/>
${ENV_BLOCK}  <key>UserName</key><string>root</string>
  <key>StandardErrorPath</key><string>/var/log/tfpeed.log</string>
</dict>
</plist>
")

# sudo make install does the lot: build (install pulls in all), drop the
# binary + plist, reload in launchd.
install(TARGETS tfpeed DESTINATION "/usr/local/libexec")
install(FILES "${PLIST}" DESTINATION "/Library/LaunchDaemons")

# kill any running copy first, don't care if it wasn't loaded
install(CODE "execute_process(COMMAND launchctl bootout system/${LABEL})")

# load it and kick it. KeepAlive keeps it up after that.
install(CODE "
    message(STATUS \"launchctl bootstrap system ${INSTALL_PLIST}\")
    execute_process(COMMAND launchctl bootstrap system \"${INSTALL_PLIST}\"
                    COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND launchctl enable system/${LABEL})
    execute_process(COMMAND launchctl kickstart -k system/${LABEL})
")

# sudo make unload to rip it back out
add_custom_target(unload
    COMMAND launchctl bootout system/${LABEL} || true
    COMMENT "launchctl bootout (needs sudo)")
