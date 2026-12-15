cmake_minimum_required(VERSION 3.16)
project(tfpeed C)

set(CMAKE_C_STANDARD 11)

set(LABEL       "com.tfpee")
set(PLIST       "${CMAKE_CURRENT_BINARY_DIR}/${LABEL}.plist")
set(INSTALL_BIN "/usr/local/libexec/tfpeed")
set(INSTALL_PLIST "/Library/LaunchDaemons/${LABEL}.plist")

add_executable(tfpeed tfpeed.c)
add_executable(tfpee_client tfpee_client.c)

# blocks + xpc are a clang thing, pull in CF
target_link_libraries(tfpeed "-framework CoreFoundation")
target_link_libraries(tfpee_client "-framework CoreFoundation")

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
  <key>UserName</key><string>root</string>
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
