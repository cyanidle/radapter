import QtQuick 2.15;

Item {
    id: root;
    property string title: "relative page";

    function heading() {
        return title;
    }

    Text { text: root.heading(); }
}
