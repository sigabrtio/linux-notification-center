import QtQuick
import org.kde.kirigami as Kirigami
import org.kde.kirigamiaddons.formcard as FormCard

// About the app: name, version, description, homepage and license, from the KAboutData set in
// main.cpp (the description and homepage are placeholders for now).
FormCard.AboutPage {
    id: page

    // The user wants to leave this page (its back button).
    signal closeRequested()

    // The title and buttons are part of the page, not a bar under the window's title bar.
    globalToolBarStyle: Kirigami.ApplicationHeaderStyle.None
    header: PageHeader {
        page: page
        showBack: true
        onBackRequested: page.closeRequested()
    }
}
