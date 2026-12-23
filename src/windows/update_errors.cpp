#include "update.hpp"
#include <winhttp.h>

namespace slate::update {
Problem networkProblem(bool image, DWORD error, DWORD httpStatus) {
    const auto title = image ? L"Could not download SlateVNC.exe" : L"Could not get the release information";
    if (httpStatus) {
        auto reason = L"GitHub returned HTTP " + std::to_wstring(httpStatus);
        switch (httpStatus) {
        case 404:
            return {title, reason + L". The requested file is missing.",
                    L"Try again after the release files are published."};
        case 407:
            return {title, L"The network proxy requires sign-in (HTTP 407).",
                    L"Check your Windows proxy settings or contact your network administrator."};
        case 429:
            return {title, reason + L" because too many requests were made.",
                    L"Wait a few minutes before checking again."};
        default:
            return {title, reason + L" instead of the requested file.",
                    httpStatus >= 500
                        ? L"Try again later. The download service may be unavailable."
                        : L"Check that your network allows access to raw.githubusercontent.com."};
        }
    }
    const auto code = L" (WinHTTP " + std::to_wstring(error) + L").";
    switch (error) {
    case ERROR_WINHTTP_NAME_NOT_RESOLVED:
        return {title, L"Windows could not resolve the server name" + code,
                L"Check your connection and DNS settings for raw.githubusercontent.com."};
    case ERROR_WINHTTP_TIMEOUT:
        return {title, L"The request timed out" + code, L"Check your connection and try again."};
    case ERROR_WINHTTP_SECURE_FAILURE:
        return {title, L"Windows could not verify the secure connection" + code,
                L"Check the date and time on this PC. If they are correct, ask your administrator to check "
                L"HTTPS access."};
    case ERROR_WINHTTP_CANNOT_CONNECT:
        return {title, L"Windows could not connect to the server" + code,
                L"Check that your network or proxy allows HTTPS access to raw.githubusercontent.com."};
    case ERROR_WINHTTP_CONNECTION_ERROR:
        return {title, L"The connection was interrupted" + code,
                L"Check your connection, then click Check now to start a fresh download."};
    default:
        return {title, L"The Windows network request failed" + code,
                L"Check your network and proxy settings. Include the error number if you ask for help."};
    }
}

Problem installProblem(DWORD status) {
    switch (status) {
    case ERROR_SUCCESS:
        return {};
    case portableAdmin:
        return {L"Portable copy running as administrator",
                L"Slate VNC blocks updates to portable copies running with administrator rights.",
                L"Exit from the tray. Open SlateVNC.exe normally in a writable folder in your profile."};
    case unsafeFileOwner:
    case unsafeFolderOwner:
        return {
            status == unsafeFileOwner ? L"SlateVNC.exe failed the ownership check"
                                      : L"The SlateVNC folder failed the ownership check",
            L"Slate VNC could not verify the owner as your own administrator account, Administrators, "
            L"SYSTEM or TrustedInstaller.",
            status == unsafeFileOwner
                ? L"Check Properties → Security → Advanced on SlateVNC.exe. Exit from the tray and ask an "
                  L"administrator to install a fresh, verified copy owned by Administrators."
                : L"Exit from the tray. Ask an administrator to create a new SlateVNC folder under Program "
                  L"Files "
                  L"owned by Administrators and install a verified copy there."};
    case unsafeFilePermissions:
    case unsafeFolderPermissions:
        return {status == unsafeFilePermissions ? L"SlateVNC.exe has unsafe permissions"
                                                : L"The SlateVNC folder has unsafe permissions",
                L"An account or group has write access that makes this update unsafe.",
                L"Ask an administrator to restore inherited Program Files permissions. Avoid granting "
                L"write access to other accounts or shared groups."};
    case cannotInspectFolder:
    case cannotInspectFile:
    case cannotInspectInstall:
        return {
            status == cannotInspectFile ? L"Could not check permissions on SlateVNC.exe"
                                        : L"Could not verify the application folder",
            status == cannotInspectInstall
                ? L"The Program Files installation folder is missing, inaccessible or a link."
                : L"Slate VNC could not read or interpret all Windows access rules.",
            L"Ask an administrator to check Properties → Security → Advanced and verify the installation."};
    case cannotCheckAccess:
        return {L"Could not check your Windows permissions",
                L"Slate VNC could not determine whether your account can replace the executable.",
                L"Exit from the tray and reopen Slate VNC normally. Then click Check installation."};
    case folderNotWritable:
    case fileNotReplaceable:
        return {status == folderNotWritable ? L"Cannot create files in the application folder"
                                            : L"Cannot replace SlateVNC.exe",
                status == folderNotWritable ? L"Your account cannot create the temporary update files here."
                                            : L"Your account lacks permission to replace this file.",
                L"Exit from the tray and use a writable folder in your profile, such as "
                L"%LOCALAPPDATA%\\Programs\\SlateVNC."};
    case fileReadOnly:
        return {L"SlateVNC.exe is read-only", L"Windows cannot replace the read-only executable.",
                L"Open Properties for SlateVNC.exe and clear Read-only if permitted. Then click Check "
                L"installation."};
    case accessChanged:
        return {L"Installation access changed",
                L"Slate VNC stopped the update because the installation no longer passed its access checks.",
                L"Click Check installation to review the current permissions, then try again."};
    case wrongAdministrator:
        return {L"Could not confirm the same administrator account",
                L"This installation needs approval from the administrator account that started Slate VNC.",
                L"Reopen Slate VNC normally and approve the update with the same account. If ownership "
                L"changed, click Check installation again."};
    case ERROR_BAD_PATHNAME:
        return {L"Unexpected application path", L"Only a regular file named SlateVNC.exe can update itself.",
                L"Exit from the tray. Keep the original filename and launch the file directly."};
    case approvalDenied:
    case ERROR_ELEVATION_REQUIRED:
        return {L"Administrator approval was blocked",
                L"Windows did not allow the update helper to run with administrator rights.",
                L"Ask your administrator to review the elevation policy or install the verified release "
                L"manually."};
    case cannotVerifyParent:
        return {L"Could not verify the running copy",
                L"The update helper could not confirm which Slate VNC process started the update.",
                L"Exit from the tray, reopen Slate VNC normally and try again."};
    case cannotRestartAsUser:
        return {
            L"Could not prepare to restart Slate VNC",
            L"The helper could not restart the app under your Windows account. Slate VNC stopped the update.",
            L"Reopen Slate VNC normally and try again. If this persists, install the update manually."};
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
        return {L"Not enough disk space", L"Windows ran out of space while preparing the update.",
                L"Free space on the drive containing SlateVNC.exe and try again."};
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
        return {L"An update file is in use", L"Windows reported a file lock in the Slate VNC folder.",
                L"Close other copies of Slate VNC or programs using the file, then try again."};
    case ERROR_ACCESS_DENIED:
        return {L"Windows denied file access",
                L"The update helper could not read or write a file in the application folder.",
                L"Check folder permissions and Windows Security protection history. For a portable copy, use "
                L"a writable folder."};
    case ERROR_CANNOT_MAKE:
    case cannotCreateStage:
    case cannotWriteStage:
        return {status == ERROR_CANNOT_MAKE ? L"Could not create the update helper"
                                            : L"Could not save the new executable",
                L"Windows could not write the temporary file beside SlateVNC.exe.",
                L"Check free disk space and folder permissions. For a portable copy, use a writable folder "
                L"in your profile."};
    case cannotReadStage:
        return {L"Could not read the saved update",
                L"Slate VNC could not read back the temporary file to verify it.",
                L"Check the drive and Windows Security protection history, then try again."};
    case stageMismatch:
    case wrongVersion:
    case ERROR_INVALID_DATA:
        return {L"Update verification failed",
                status == wrongVersion
                    ? L"The saved file's version or original filename did not match the release."
                : status == stageMismatch
                    ? L"The file written to disk did not match the signed release."
                    : L"Slate VNC could not verify the signed update before installation.",
                L"Click Check now to download a fresh copy. Do not run the rejected file."};
    case backupExists:
        return {L"Backup file already exists", L"Slate VNC stopped to avoid overwriting a backup.",
                L"Keep the backup and click Check now to begin a new attempt."};
    case ERROR_PROCESS_ABORTED:
        return {
            L"The update helper could not start", L"Windows could not launch the temporary update process.",
            L"Check Windows Security protection history or ask an administrator to review app restrictions."};
    case ERROR_INVALID_HANDLE:
        return {L"Could not pass the update to the helper",
                L"Slate VNC could not establish a private connection between the app and the update helper.",
                L"Exit from the tray and reopen Slate VNC. If this persists, install the update manually."};
    case ERROR_TIMEOUT:
        return {L"The update helper timed out",
                L"Slate VNC did not receive confirmation that the helper was ready.",
                L"Wait a moment and try again. Check whether Windows blocked the update helper."};
    case viewersConnected:
        return {L"Viewers are still connected", L"Restarting Slate VNC would disconnect active viewers.",
                L"Wait for viewers to leave or disconnect them before installing."};
    case serviceUnavailable:
        return {L"The Slate VNC service is not available",
                L"The service installs updates while access at the sign-in screen is allowed, and it is not "
                L"running.",
                L"Close this window and click Start server. Then try again."};
    case otherOwner:
        return {L"Another account manages Slate VNC",
                L"Only the account that allowed access at the sign-in screen can install updates.",
                L"Install the update from that account, or run Slate VNC as administrator."};
    case otherFiles:
        return {L"Unknown files in the application folder",
                L"The SlateVNC folder under Program Files contains other files. Windows could load them with "
                L"full rights.",
                L"Move everything except SlateVNC.exe to another folder and try again."};
    case cannotSecureFolder:
        return {L"Could not protect the application folder",
                L"Windows did not limit write access to the SlateVNC folder under Program Files.",
                L"Ask an administrator to delete that folder and try again."};
    case cannotCreateService:
        return {L"Could not set up the service", L"Windows did not create the Slate VNC service.",
                L"Restart Windows and try again. A security policy can also block new services."};
    case cannotStartService:
        return {L"The service did not start", L"Windows could not start the Slate VNC service.",
                L"Check Windows Security protection history and the Windows event log, then try again."};
    case cannotStopService:
        return {L"The service did not stop", L"The Slate VNC service was still running after 30 seconds.",
                L"Restart Windows and try again."};
    case cannotCreateId:
        return {L"Could not start a secure update", L"Windows could not generate a unique update identifier.",
                L"Restart Slate VNC and try again."};
    default:
        return {L"Could not prepare the update",
                L"The update stopped before replacing SlateVNC.exe. Error code " + std::to_wstring(status) +
                    L".",
                L"Try again. If the problem persists, copy the details and include them in your report."};
    }
}
} // namespace slate::update
