<h2>Begleitmaterial zum Vortrag „PCB-Design: Von der Idee zur Platine“ (Tech & Treats)</h2>

<p>Dieses Repository gehört zum Tech-&-Treats-Vortrag über den Kiteduino, einen Lichtwecker auf Basis eines ESP32-C3. 
  Im Vortrag geht es zuerst um den Weg von der Idee über Schaltplan und Layout in KiCad bis zur fertig bestückten Platine.
  Danach wird die Hardware mit der Arduino IDE programmiert. 
  Hier liegt der Code dazu: In Kiteduino_PartExamples steht für jedes Bauteil ein eigener kleiner Sketch (Taster, Drehgeber, OLED, LEDs, Summer, Lichtsensor, RTC und Speicher). 
  Kiteduino_fullExample setzt diese Bausteine zur vollständigen Wecker-Firmware zusammen. Alle Beispiele nutzen dieselbe Pinbelegung und laufen deshalb ohne Änderungen auf der fertigen Platine.</p>

<h3>Board-Dashboard</h3>

<p>Mit dem Web-Dashboard lässt sich jedes Bauteil der fertigen Platine direkt im Browser testen (Chrome oder Edge, über Web Serial per USB-C).
  Die Firmware dazu liegt in Kiteduino_Dashboard, die Weboberfläche in Kiteduino_WebDashboard. Ohne Board zeigt der Demo-Modus, wie alles funktioniert.
  Details stehen in <a href="Kiteduino_WebDashboard/README.md">Kiteduino_WebDashboard/README.md</a>.</p>

<p><img src="Kiteduino_WebDashboard/assets/dashboard-screenshot.png" alt="Kiteduino Board-Dashboard im Demo-Modus" width="800"></p>
