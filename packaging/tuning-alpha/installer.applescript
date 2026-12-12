-- package_tuning_alpha.py replaces @VERSION@ before compiling this installer app.
on run
	display dialog "This installs Sattari Auto Pitch and POLY (alpha @VERSION@) as Audio Unit and VST3 plug-ins for your user account. Earlier versions in your account are replaced." & return & return & "Save your work and quit Logic, Live and other music apps first." with title "Install Auto Pitch + POLY" buttons {"Cancel", "Install"} default button "Install" cancel button "Cancel"
	try
		set report to do shell script "/bin/bash " & quoted form of POSIX path of (path to resource "install_payload.sh")
	on error message
		display dialog "Auto Pitch and POLY could not be installed. Nothing was changed for a plug-in that failed." & return & return & message with title "Install Auto Pitch + POLY" buttons {"OK"} default button "OK" with icon stop
		return
	end try
	set done to "Auto Pitch and POLY are installed. Open your music app and rescan plug-ins if they do not appear right away."
	if report is not "" then set done to done & return & return & report
	display dialog done with title "Install Auto Pitch + POLY" buttons {"OK"} default button "OK"
end run
