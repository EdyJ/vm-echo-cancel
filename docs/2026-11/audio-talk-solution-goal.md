In this session we will focus on resolving a long standing issue I have on this machine when participating in calls and video calls.

What I want:

	- Use regular speakers (no headphones, no earbuds)
	- Use a standard microphone (e.g. webcam, which grabs voice quite good), or some standup mic, not necessarily
	- Optional: play ambient music to me through the same speakers, lower volume.

What happens is that people participating in the call:

	- Often hear themselves.
	- Often also hear the music I'm playing.

Non-typical tools I use:

	- VoiceMeeter (Banana). I configure my machine volume and other's volume independently here.
	- NVidia Broadcast, with clears the microphone input from external noise.

What I expected: I expected that the could be some driver, device, option, technology, plugin, tool, anything that:

	1. Is aware of whatever audio output the machine is playing through the speakers (music, voices, anything).
	2. Analyzes the audio input that is coming from the microphone.
	3. Recognizes the specific parts of the audio input that contains elements that have been played as audio output, and subtract/cancel them from the input before it's passed on.

Optimal situation: I'm listening to my music, people in the call is talking, I'm also talking, everything at the same time. The mic passes on my voice clean, exclusively. Nothing that plays through the speakers reaches the call. Other sounds in the room might also pass if I don't use NVidia Broadcast (eg. clapping, typing noise). The rule for the solution is: anything playing through the speakers cannot be transmitted as audio input.

I remember that in a previous machine I was able to reach a sweet spot where the "What I want" worked nicely. I recall it used some "Echo cancelation" or "Feedback cancelation" option in the mic options of the audio driver. However, it was very fragile: after some time, perhaps after software updates or internal audio setup changes, I was unable to reach it again, even using the same setup and options. All this comes from my memories, as quite a few years passed since then, so it may be imprecise. But that "sweet spot" occurred, I'm sure about that.

Lets tackle this task in phases.

1. Tell me how have you understood the issue, and what do you think about it. Let's discuss about feasibility, approaches, thoughts in general until we have a mutual understanding and a clear idea of what we are dealing with.

2. Examine my machine for audio setup, devices, capabilities, etc. You should have the PowerShell tool available. Understand how I set up and use the audio devices and tools in this machine. Ideally, the solution should work in other machines as well, but we can focus first on this one.

3. Think and discuss about possible solutions and approaches. Is there some solution available out there? (tool, source code, algorithm, paper...) Can we do something with what we have? Should we develop some tool, or even audio driver, to fit our requirements?

Once we mutually agree on a clear path to the solution, then we will plan the development steps.

Be brief and concise. No long explanations (I'll ask if I need elaboration). Tell me what I need to know to take decisions. Assume an expert reader.