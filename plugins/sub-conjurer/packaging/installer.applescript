-- build_dmg.sh replaces @VERSION@ before compiling this installer app.
on run
	display dialog "This installs Sub Conjurer @VERSION@ as Audio Unit and VST3 plug-ins for your user account. Any earlier version is replaced." & return & return & "Save your work and quit Logic, Live and other music apps first." with title "Install Sub Conjurer" buttons {"Cancel", "Install"} default button "Install" cancel button "Cancel"
	try
		do shell script "/bin/bash " & quoted form of POSIX path of (path to resource "install_payload.sh")
	on error message
		display dialog "Sub Conjurer could not be installed." & return & return & message with title "Install Sub Conjurer" buttons {"OK"} default button "OK" with icon stop
		return
	end try
	display dialog "Sub Conjurer @VERSION@ is installed. Open your music app and rescan plug-ins if it does not appear right away." with title "Install Sub Conjurer" buttons {"OK"} default button "OK"
end run
