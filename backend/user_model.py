from flask_login import UserMixin

class User(UserMixin):
    def __init__(self, uid, email):
        """
        Klasa użytkownika wymagana przez Flask-Login.
        Przechowuje ID (uid z Firebase) i email.
        """
        self.id = uid
        self.email = email