# train_model.py
import joblib
import numpy as np
import pandas as pd
from sklearn.ensemble import RandomForestRegressor
from sklearn.model_selection import train_test_split
from sklearn.preprocessing import StandardScaler
from sklearn.metrics import mean_absolute_error, r2_score

# load data (synthetic or real)
df = pd.read_csv("synthetic_usage.csv")

# features & target
FEATURES = ['avg_voltage','avg_current','avg_power','usage_hours_per_day','load_motor_ratio','tariff']
TARGET = 'monthly_bill'

X = df[FEATURES].values
y = df[TARGET].values

# split
X_train, X_test, y_train, y_test = train_test_split(X, y, test_size=0.18, random_state=42)

# scaler
scaler = StandardScaler().fit(X_train)
X_train_s = scaler.transform(X_train)
X_test_s  = scaler.transform(X_test)

# model
model = RandomForestRegressor(n_estimators=200, max_depth=12, random_state=42, n_jobs=-1)
model.fit(X_train_s, y_train)

# eval
y_pred = model.predict(X_test_s)
mae = mean_absolute_error(y_test, y_pred)
r2 = r2_score(y_test, y_pred)
print(f"MAE: {mae:.2f} | R2: {r2:.3f}")

# save
joblib.dump(model, "bill_model.pkl")
joblib.dump(scaler, "scaler.pkl")
print("Saved bill_model.pkl and scaler.pkl")
