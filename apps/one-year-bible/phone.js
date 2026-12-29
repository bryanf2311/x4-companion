// One Year Bible: when the app opens on the X4, send today's date, so the X4 can
// open today's reading. The book itself is in the app.
var MONTHS = ["January", "February", "March", "April", "May", "June", "July",
              "August", "September", "October", "November", "December"];

x4.onOpen(function () {
  var now = new Date();
  x4.send({ today: MONTHS[now.getMonth()] + " " + now.getDate() });
});

x4.onMessage(function (data) {});
