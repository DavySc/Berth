# Task board web prototype

One file, no build, no server: open `index.html`. Not connected to `lb`: the log, the "lb" that can refuse a move, and the agents are simulated in the page.

It tries out three ideas from `design/standalone-proposal.md`: optimistic moves (the card moves at once, rolls back with the rule's message if `lb` refuses; try dragging #57 to Done), a change counter (footer) that surfaces would poll for "changes since N", and a drawer that shows what each read tier would cost an agent in tokens. Touch: tap a card for actions, long-press and drag to move it (edges scroll), swipe for columns, "+ New idea" to type one. Keyboard: h j k l, R, P, N, Enter, Ctrl K.
